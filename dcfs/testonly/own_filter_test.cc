// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/testonly/own_filter.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/subprocess.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using std::literals::string_view_literals::operator""sv;
using testing::HasSubstr;
using testing::IsEmpty;

TEST(OwnFilterTest, ATestFilterAndATargetsOwnFilterConflict) {
  EXPECT_THAT(OwnFilterConflict("A.B", "/test/run\0--gtest_filter=C.*\0"sv),
              HasSubstr("--test_filter on a target with its own filter is not "
                        "supported"));
}

TEST(OwnFilterTest, ATestFilterAloneIsFine) {
  EXPECT_THAT(OwnFilterConflict("A.B", "/test/run\0--dcfs_wrappers=suite\0"sv),
              IsEmpty());
}

TEST(OwnFilterTest, ATargetsOwnFilterAloneIsFine) {
  EXPECT_THAT(
      OwnFilterConflict(std::nullopt, "/test/run\0--gtest_filter=C\0"sv),
      IsEmpty());
}

TEST(OwnFilterTest, AnEmptyTestFilterIsNoFilter) {
  EXPECT_THAT(OwnFilterConflict("", "/test/run\0--gtest_filter=C\0"sv),
              IsEmpty());
}

// The case this binary's second run is of: it needs no filter of its own, as
// it passes in this one too.
TEST(InnerRun, Passes) {}

struct Child {
  bool ok = false;
  std::string output;
};

// This binary again, with `flags`, and `environment` added to its own.
Child RunSelf(std::vector<std::string> flags,
              std::vector<std::pair<std::string, std::string>> environment) {
  std::vector<std::string> argv = {"own_filter_test"};
  argv.insert(argv.end(), flags.begin(), flags.end());
  absl::StatusOr<ProgramRun> run = RunProgram(
      "/proc/self/exe", argv, Capture::kOutput, {.environment = environment});
  if (!run.ok()) {
    ADD_FAILURE() << "cannot run this binary again: " << run.status();
    return {};
  }
  return {.ok = run->wait_status == 0, .output = run->output};
}

// The environment really is registered, linked and in the binary, and really
// fails the run.
TEST(OwnFilterRun, AnEnvironmentFilterAndATargetsOwnFilterFailTheRun) {
  Child run = RunSelf({"--gtest_filter=InnerRun.Passes"},
                      {{"GTEST_FILTER", "InnerRun.Passes"}});
  EXPECT_FALSE(run.ok) << run.output;
  EXPECT_THAT(run.output, HasSubstr("--test_filter on a target with its own "
                                    "filter is not supported"));
}

TEST(OwnFilterRun, AnEnvironmentFilterAloneRunsItsCase) {
  Child run = RunSelf({}, {{"GTEST_FILTER", "InnerRun.Passes"}});
  EXPECT_TRUE(run.ok) << run.output;
  EXPECT_THAT(run.output, HasSubstr("Running 1 test"));
}

}  // namespace
}  // namespace dcfs
