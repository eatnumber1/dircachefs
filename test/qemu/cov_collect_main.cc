// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// cov_collect --disk IMG --llvm-profdata P --llvm-cov C --coverage-dir DIR
//     --name NAME [--lcov-copy DIR] OBJECT...
// Turns the profiles on a guest's coverage disk into the run's lcov file
// (cov_collect.h). With DCFS_KEEP_PROFRAW=1 in its environment the raw
// profiles are kept below --lcov-copy too. Exits 0, or 1 having said why.
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "test/qemu/cov_collect.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace {

constexpr int kUsageStatus = 2;

// Reads the flags and objects of `arguments` into `collection`; false, having
// said why, when one has no value or one that is required is missing.
bool ParseArguments(const std::vector<std::string> &arguments,
                    dcfs::CoverageCollection *collection) {
  std::pair<std::string_view, std::string *> table[] = {
      {"--disk", &collection->disk},
      {"--llvm-profdata", &collection->llvm_profdata},
      {"--llvm-cov", &collection->llvm_cov},
      {"--coverage-dir", &collection->coverage_dir},
      {"--name", &collection->name},
      {"--lcov-copy", &collection->lcov_copy_dir}};
  for (std::size_t index = 0; index < arguments.size(); ++index) {
    std::string *place = nullptr;
    for (const auto &[name, value] : table) {
      if (arguments[index] == name) place = value;
    }
    if (place == nullptr) {
      collection->objects.push_back(arguments[index]);
    } else if (index + 1 < arguments.size()) {
      *place = arguments[++index];
    } else {
      absl::FPrintF(stderr, "cov_collect: %s takes a value\n",
                    arguments[index]);
      return false;
    }
  }
  if (collection->disk.empty() || collection->coverage_dir.empty() ||
      collection->llvm_profdata.empty() || collection->llvm_cov.empty() ||
      collection->name.empty()) {
    absl::FPrintF(stderr,
                  "cov_collect: --disk, --llvm-profdata, --llvm-cov, "
                  "--coverage-dir and --name are required\n");
    return false;
  }
  return true;
}

}  // namespace

int main(int argc, char **argv) {
  dcfs::CoverageCollection collection;
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::span<char *> rest = argv_span.subspan(1);
  if (!ParseArguments(std::vector<std::string>(rest.begin(), rest.end()),
                      &collection)) {
    return kUsageStatus;
  }
  absl::StatusOr<dcfs::Environment> environment =
      dcfs::EnvironmentOfThisProcess();
  if (!environment.ok()) {
    absl::FPrintF(stderr, "cov_collect: %s\n", environment.status().ToString());
    return 1;
  }
  collection.keep_profraw = environment->Get("DCFS_KEEP_PROFRAW") == "1";
  absl::Status status = dcfs::CollectCoverage(collection);
  if (!status.ok()) {
    absl::FPrintF(stderr, "cov_collect: %s\n", status.ToString());
    return 1;
  }
  return 0;
}
