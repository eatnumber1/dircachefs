// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/testonly/own_filter.h"

#include <fcntl.h>

#include <optional>
#include <string>
#include <string_view>

#include "absl/container/flat_hash_map.h"
#include "absl/log/check.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_split.h"
#include "bedrock/environment.h"
#include "bedrock/fd.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "gtest/gtest.h"

namespace bedrock {

std::string OwnFilterConflict(std::optional<std::string_view> env_filter,
                              std::string_view cmdline) {
  if (!env_filter.has_value() || env_filter->empty()) return "";
  for (std::string_view arg : absl::StrSplit(cmdline, '\0')) {
    if (absl::StartsWith(arg, "--gtest_filter=")) {
      return "--test_filter on a target with its own filter is not supported "
             "(the target's arguments hold " +
             std::string(arg) + ", which gtest would run in place of " +
             std::string(*env_filter) + ")";
    }
  }
  return "";
}

namespace {

// Fails the run before its first case when --test_filter and the target's own
// --gtest_filter are both there.
class OwnFilterEnvironment : public ::testing::Environment {
 public:
  void SetUp() override {
    absl::StatusOr<absl::flat_hash_map<std::string, std::string>> environment =
        ReadEnvironment();
    CHECK_OK(environment);
    std::optional<std::string_view> filter;
    if (auto found = environment->find("GTEST_FILTER");
        found != environment->end()) {
      filter = found->second;
    }
    absl::StatusOr<FileDescriptor> fd =
        syscalls::open("/proc/self/cmdline", O_RDONLY);
    CHECK_OK(fd);
    absl::StatusOr<std::string> cmdline = ReadAll(*fd);
    CHECK_OK(cmdline);
    std::string conflict = OwnFilterConflict(filter, *cmdline);
    if (!conflict.empty()) FAIL() << conflict;
  }
};

// Installed when the binary starts, before RUN_ALL_TESTS: the library is
// alwayslink. The main is gtest_main's, so only a global's constructor runs
// before it.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wglobal-constructors"
[[maybe_unused]] const ::testing::Environment *environment =
    ::testing::AddGlobalTestEnvironment(new OwnFilterEnvironment);
#pragma clang diagnostic pop

}  // namespace

}  // namespace bedrock
