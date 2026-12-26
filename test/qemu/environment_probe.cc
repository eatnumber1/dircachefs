// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What this process reads of its own environment, for
// environment_probe_test: a test runs it under an environment of its own
// making and checks the line it prints.
//   environment_probe entries     the number of variables, or the error
//   environment_probe shard-word  CostShardWordFromEnvironment() between
//                                 brackets, as cost_report prints it
#include <cstddef>
#include <span>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "test/qemu/cost_line.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace {

int Entries() {
  absl::StatusOr<dcfs::Environment> environment =
      dcfs::EnvironmentOfThisProcess();
  if (!environment.ok()) {
    absl::PrintF("error: %v\n", environment.status());
    return 1;
  }
  absl::PrintF("entries: %d\n", environment->Entries().size());
  return 0;
}

int ShardWord() {
  absl::PrintF("[%s]\n", dcfs::CostShardWordFromEnvironment());
  return 0;
}

}  // namespace

int main(int argc, char **argv) {
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::span<char *> rest = argv_span.subspan(1);
  std::vector<std::string_view> args(rest.begin(), rest.end());
  if (args.size() == 1 && args[0] == "entries") return Entries();
  if (args.size() == 1 && args[0] == "shard-word") return ShardWord();
  absl::FPrintF(stderr, "usage: environment_probe entries|shard-word\n");
  return 2;
}
