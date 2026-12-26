// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/nfs_server.h"

// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"

namespace dcfs {
namespace {

std::vector<std::string> VersionFlags(NfsVersion version) {
  if (version == NfsVersion::kV3) {
    return {"--nfs-version", "3", "--no-nfs-version", "4"};
  }
  if (version == NfsVersion::kV3AndV4) {
    return {"--nfs-version", "3", "--nfs-version", "4"};
  }
  return {"--no-nfs-version", "3", "--nfs-version", "4"};
}

}  // namespace

absl::StatusOr<std::string> StartNfsd(std::vector<std::string> command,
                                      NfsVersion version, int lease_seconds) {
  RET_CHECK(!command.empty()) << "StartNfsd of no command";
  command.insert(command.end(), {"--grace-time", "10", "--lease-time",
                                 absl::StrCat(lease_seconds)});
  std::vector<std::string> flags = VersionFlags(version);
  command.insert(command.end(), flags.begin(), flags.end());
  command.emplace_back("8");
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(command[0], command, Capture::kOutput));
  if (!WIFEXITED(run.wait_status) || WEXITSTATUS(run.wait_status) != 0) {
    return InternalErrorBuilder()
           << "`" << absl::StrJoin(command, " ") << "` "
           << DescribeWaitStatus(run.wait_status) << ": " << run.output;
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

std::vector<std::string> NfsMountArgs(NfsClientVersion version,
                                      std::string_view source,
                                      std::string_view target,
                                      std::string_view extra_options) {
  std::string_view options = "vers=3";
  std::string_view type = "nfs";
  switch (version) {
    case NfsClientVersion::kV3:
      break;
    case NfsClientVersion::kV40:
      options = "vers=4.0";
      type = "nfs4";
      break;
    case NfsClientVersion::kV41:
      options = "vers=4.1";
      type = "nfs4";
      break;
    case NfsClientVersion::kV42:
      options = "vers=4.2";
      type = "nfs4";
      break;
  }
  std::string joined = extra_options.empty()
                           ? std::string(options)
                           : absl::StrCat(options, ",", extra_options);
  return {"-t",   std::string(type),   "-o",
          joined, std::string(source), std::string(target)};
}

absl::StatusOr<int64_t> NfsClientCalls(std::string_view op) {
  ASSIGN_OR_RETURN(std::string stats,
                   ReadFileToString("/proc/self/mountstats"));
  std::string field = absl::StrCat(op, ":");
  int64_t calls = 0;
  for (std::string_view line : absl::StrSplit(stats, '\n')) {
    std::vector<std::string_view> words =
        absl::StrSplit(line, absl::ByAnyChar(" \t"), absl::SkipEmpty());
    int64_t count = 0;
    if (words.size() > 1 && words[0] == field &&
        absl::SimpleAtoi(words[1], &count)) {
      calls += count;
    }
  }
  return calls;
}

}  // namespace dcfs
