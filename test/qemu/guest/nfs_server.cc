// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/nfs_server.h"

// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_join.h"
#include "dcfs/ret_check.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/testonly/process.h"

namespace dcfs {
namespace {

std::vector<std::string> VersionFlags(NfsVersion version) {
  if (version == NfsVersion::kV3) {
    return {"--nfs-version", "3", "--no-nfs-version", "4"};
  }
  return {"--no-nfs-version", "3", "--nfs-version", "4"};
}

}  // namespace

absl::StatusOr<std::string> StartNfsd(std::vector<std::string> command,
                                      NfsVersion version) {
  RET_CHECK(!command.empty()) << "StartNfsd of no command";
  command.insert(command.end(), {"--grace-time", "10", "--lease-time", "30"});
  std::vector<std::string> flags = VersionFlags(version);
  command.insert(command.end(), flags.begin(), flags.end());
  command.emplace_back("8");
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(command[0], command, Capture::kOutput));
  if (!WIFEXITED(run.wait_status) || WEXITSTATUS(run.wait_status) != 0) {
    return InternalErrorBuilder()
           << "`" << absl::StrJoin(command, " ") << "` "
           << testonly::DescribeWaitStatus(run.wait_status) << ": "
           << run.output;
  }
  return std::move(run.output);
}

std::vector<std::string> RpcMountdArgs(NfsVersion version) {
  std::vector<std::string> args = VersionFlags(version);
  args.emplace_back("--foreground");
  return args;
}

std::vector<std::string> NfsMountArgs(NfsVersion version,
                                      std::string_view source,
                                      std::string_view target) {
  if (version == NfsVersion::kV3) {
    return {
        "-t", "nfs", "-o", "vers=3", std::string(source), std::string(target)};
  }
  return {
      "-t", "nfs4", "-o", "vers=4.0", std::string(source), std::string(target)};
}

}  // namespace dcfs
