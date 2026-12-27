// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/parser_proof/linked_licences.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr std::string_view kFiles =
    "# path | licence | role | why\n"
    "\n"
    "proof/stand_in.cc | GPL-2.0-only OR PolyForm-Noncommercial-1.0.0 | "
    "test-only | ours\n"
    "proof/glue.c | GPL-2.0-only | test-only | ours\n";
constexpr std::string_view kRepositories =
    R"({"decl": {
    "@@//": "PolyForm-Noncommercial-1.0.0",
    "@@//proof:glue.c": "MIT",
    "@@absl+": "Apache-2.0",
    "@@kernel": "GPL-2.0-only",
    "@@mixed//:part": "MIT",
    "@@libcxx": "Apache-2.0 WITH LLVM-exception"},
  "exempt": {
    "@@lib//:layouts.h": "LGPL-2.1, used only as section 5 of the licence )"
    R"(leaves unrestricted, which a test proves",
    "@@lib//:tool": "run, not linked"}})";

std::vector<std::string> Refused(const std::vector<std::string> &labels,
                                 ModuleSide side) {
  absl::StatusOr<DeclaredLicences> licences =
      ParseDeclaredLicences(kFiles, kRepositories);
  if (!licences.ok()) return {licences.status().ToString()};
  return RefusedInModule(labels, side, *licences);
}

TEST(LinkedLicencesTest, WhatOffersBothLicencesGoesOnBothSides) {
  std::vector<std::string> both = {"@@//proof:stand_in.cc",
                                   "@@libcxx//include:span"};
  EXPECT_THAT(Refused(both, ModuleSide::kKernel), IsEmpty());
  EXPECT_THAT(Refused(both, ModuleSide::kDcfs), IsEmpty());
}

TEST(LinkedLicencesTest, DcfsIsNotLinkedWithTheKernel) {
  EXPECT_THAT(
      Refused({"@@//proof:glue.c", "@@kernel//:kernel/sys.c",
               "@@//dcfs:as_caller.cc", "@@absl+//absl/status:status.cc"},
              ModuleSide::kKernel),
      ElementsAre("@@//dcfs:as_caller.cc: PolyForm-Noncommercial-1.0.0",
                  "@@absl+//absl/status:status.cc: Apache-2.0"));
}

TEST(LinkedLicencesTest, CodeUnderTheGplAloneIsNotLinkedWithDcfs) {
  EXPECT_THAT(
      Refused({"@@//dcfs:as_caller.cc", "@@//proof:glue.c",
               "@@absl+//absl/status:status.cc", "@@kernel//:kernel/sys.c"},
              ModuleSide::kDcfs),
      ElementsAre("@@//proof:glue.c: GPL-2.0-only",
                  "@@kernel//:kernel/sys.c: GPL-2.0-only"));
}

TEST(LinkedLicencesTest, WhatHasNoLicenceGoesOnNoSide) {
  std::vector<std::string> unknown = {"@@new//:a.c", "@@mixed//:b.c", "a.c"};
  std::string_view why =
      ": its repository has no licence in tools/licenses.json";
  for (ModuleSide side : {ModuleSide::kKernel, ModuleSide::kDcfs}) {
    EXPECT_THAT(Refused(unknown, side),
                ElementsAre("@@new//:a.c" + std::string(why),
                            "@@mixed//:b.c" + std::string(why),
                            "a.c" + std::string(why)));
  }
}

TEST(LinkedLicencesTest, AHeaderWhoseUseIsUnrestrictedGoesOnBothSides) {
  for (ModuleSide side : {ModuleSide::kKernel, ModuleSide::kDcfs}) {
    EXPECT_THAT(
        Refused({"@@lib//:layouts.h", "@@lib//:tool", "@@lib//:other.h"}, side),
        ElementsAre("@@lib//:tool: its repository has no licence in "
                    "tools/licenses.json",
                    "@@lib//:other.h: its repository has no licence in "
                    "tools/licenses.json"));
  }
}

TEST(LinkedLicencesTest, WithNoExemptionsNothingIsUnrestricted) {
  absl::StatusOr<DeclaredLicences> licences =
      ParseDeclaredLicences(kFiles, R"({"decl": {"@@absl+": "Apache-2.0"}})");
  ASSERT_TRUE(licences.ok()) << licences.status();
  EXPECT_THAT(licences->unrestricted, IsEmpty());
}

TEST(LinkedLicencesTest, ListsThatCannotBeReadAreErrors) {
  EXPECT_EQ(ParseDeclaredLicences("a.c | MIT\n", kRepositories).status().code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(ParseDeclaredLicences(kFiles, "{").status().code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(ParseDeclaredLicences(kFiles, "{}").status().code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(
      ParseDeclaredLicences(kFiles, R"({"decl": {"@@a": 1}})").status().code(),
      absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(ParseDeclaredLicences(kFiles, R"({"decl": {}, "exempt": {"a": 1}})")
                .status()
                .code(),
            absl::StatusCode::kInvalidArgument);
}

}  // namespace
}  // namespace dcfs
