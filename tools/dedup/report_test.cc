// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The report that functions.bzl builds ($REPORT) of two sources, one with a
// renamed copy of a function of the other, says so and says nothing else.
#include <string>

#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;

TEST(ReportTest, NamesTheCopy) {
  ASSERT_OK_AND_ASSIGN(std::string report,
                       ScriptReadFile(ScriptPathFromEnv("REPORT")));
  EXPECT_EQ(report,
            "Families of similar functions: 1, of 1 pairs\n"
            "\n2 functions, two of them 100% the same\n"
            "  tools/dedup/testdata/copied_one.cc:12-18 SumOfSquares "
            "(40 tokens)\n"
            "  tools/dedup/testdata/copied_two.cc:6-12 EvenSquares "
            "(40 tokens)\n");
}

TEST(ReportTest, OnlyOurFunctionsAreRead) {
  ASSERT_OK_AND_ASSIGN(std::string functions,
                       ScriptReadFile(ScriptPathFromEnv("FUNCTIONS")));
  EXPECT_THAT(functions, HasSubstr("\tUnlike\t"));
  EXPECT_THAT(functions, Not(HasSubstr("external/")));
  EXPECT_THAT(functions, Not(HasSubstr("MadeCopy")));
}

}  // namespace
}  // namespace dcfs
