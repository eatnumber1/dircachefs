// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks of spec_check.h over every TLC run of //formal, which the query
// $TLC_RUNS_QUERY lists.
#include <cstddef>
#include <string>
#include <vector>

#include "bedrock/testonly/assert_ok_and_assign.h"
#include "formal/spec_check/spec_check.h"
#include "formal/spec_check/subsumed_runs.h"
#include "formal/spec_check/tlc_runs.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::testing::IsEmpty;
using ::testing::SizeIs;

TEST(ModelSpecsTest, EveryRunPassesTheChecks) {
  ASSERT_OK_AND_ASSIGN(std::string query,
                       ScriptReadFile(ScriptPathFromEnv("TLC_RUNS_QUERY")));
  ASSERT_OK_AND_ASSIGN(std::vector<TlcRun> runs, ParseTlcRuns(query));
  // chosen: well below the number of the runs, so that a query that lists few
  // of them does not pass.
  constexpr size_t kFewestRuns = 100;
  ASSERT_THAT(runs, SizeIs(::testing::Gt(kFewestRuns)));
  ASSERT_OK_AND_ASSIGN(std::string work, ScriptNewDirectory("work"));
  ASSERT_OK_AND_ASSIGN(SpecsRead read,
                       CheckSpecs(ScriptPathFromEnv("SANY_DUMP"), work, runs));
  std::vector<std::string> lines;
  lines.reserve(read.findings.size());
  for (const SpecFinding &finding : read.findings) {
    lines.push_back(FormatSpecFinding(finding));
  }
  EXPECT_THAT(lines, IsEmpty());
  EXPECT_EQ(read.runs.size(), runs.size());
  EXPECT_THAT(SubsumedRuns(read.runs), IsEmpty());
  EXPECT_THAT(ViewsWithoutEpochProperty(read.runs), IsEmpty());
}

}  // namespace
}  // namespace dcfs
