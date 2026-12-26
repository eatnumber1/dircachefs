// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// buildbuddy_log INVOCATION_ID //target [FILE [SHARD]]
//
// Prints FILE (test.log, the default, or a file of the test's undeclared
// outputs, such as test.outputs/serial.log) of the test //target in the
// BuildBuddy invocation INVOCATION_ID. A sharded test needs its SHARD when
// more than one shard has the file. The API key comes from ~/.bazelrc
// (tools/buildbuddy_log.h). Exit status 1 is a failed fetch, 2 a usage error
// or no key.

#include <fcntl.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "tools/base/environment.h"
#include "tools/buildbuddy_log.h"
#include "tools/process_runner.h"

namespace {

constexpr char kUsage[] =
    "usage: buildbuddy_log INVOCATION_ID //target [FILE [SHARD]]\n";
constexpr int kFetchFailed = 1;
constexpr int kNoFetch = 2;
// The arguments of a run, the program's own name counting.
constexpr int kWithTarget = 3;
constexpr int kWithFile = 4;
constexpr int kFileArgument = 3;
constexpr int kWithShard = 5;
constexpr int kShardArgument = 4;

absl::StatusOr<std::string> ReadBazelrc(std::string_view home) {
  ASSIGN_OR_RETURN(
      dcfs::FileDescriptor fd,
      dcfs::syscalls::open(absl::StrCat(home, "/.bazelrc"), O_RDONLY));
  return dcfs::ReadAll(fd);
}

}  // namespace

// The standard library throws only on allocation failure, which this tool does
// not handle (no catch: style 1.2).
// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  // The one place argv gets a length (bedrock/span_of.h).
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::vector<std::string_view> args(argv_span.begin(), argv_span.end());
  if (argc < kWithTarget || argc > kWithShard) {
    absl::FPrintF(stderr, "%s", kUsage);
    return kNoFetch;
  }
  auto environment = dcfs::ReadEnvironment();
  if (!environment.ok()) {
    absl::FPrintF(stderr, "buildbuddy_log: %s\n",
                  environment.status().ToString());
    return kNoFetch;
  }
  absl::StatusOr<std::string> bazelrc = ReadBazelrc((*environment)["HOME"]);
  absl::StatusOr<std::string> key =
      bazelrc.ok() ? dcfs::ParseApiKey(*bazelrc) : bazelrc.status();
  absl::StatusOr<std::string> curl =
      dcfs::ResolveProgram("curl", (*environment)["PATH"]);
  if (!key.ok() || !curl.ok()) {
    absl::FPrintF(stderr, "buildbuddy_log: %s\n",
                  (key.ok() ? curl.status() : key.status()).ToString());
    return kNoFetch;
  }
  dcfs::BuildBuddy service{.curl = *curl, .key = *key};
  for (const auto &[name, value] : *environment) {
    service.environment.emplace(name, value);
  }
  std::optional<int64_t> shard;
  if (argc == kWithShard) {
    int64_t number = 0;
    if (!absl::SimpleAtoi(args[kShardArgument], &number)) {
      absl::FPrintF(stderr, "%s", kUsage);
      return kNoFetch;
    }
    shard = number;
  }
  absl::StatusOr<std::string> contents = dcfs::FetchTestFile(
      service, args[1], args[2],
      argc >= kWithFile ? args[kFileArgument] : "test.log", shard);
  if (!contents.ok()) {
    absl::FPrintF(stderr, "buildbuddy_log: %s\n", contents.status().ToString());
    return kFetchFailed;
  }
  absl::FPrintF(stdout, "%s", *contents);
  return 0;
}
