// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The source files linked into the modules of a package's proofs
// (linked_licences.bzl) go together. `LINKED` names the file of their labels,
// `SIDE` says whether the modules have the kernel's code or dcfs's, and `FILES`
// and `REPOSITORIES` name the lists of licences.
#include <string>
#include <vector>

#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/parser_proof/linked_licences.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::testing::AnyOf;
using ::testing::IsEmpty;
using ::testing::Not;

TEST(LinkedLicencesTreeTest, KernelCodeAndDcfsAreNeverInOneModule) {
  ASSERT_OK_AND_ASSIGN(std::string linked,
                       ReadFileToString(RequiredVariable("LINKED")));
  ASSERT_OK_AND_ASSIGN(std::string files,
                       ReadFileToString(RequiredVariable("FILES")));
  ASSERT_OK_AND_ASSIGN(std::string repositories,
                       ReadFileToString(RequiredVariable("REPOSITORIES")));
  ASSERT_OK_AND_ASSIGN(DeclaredLicences licences,
                       ParseDeclaredLicences(files, repositories));
  std::string side = RequiredVariable("SIDE");
  ASSERT_THAT(side, AnyOf("kernel", "dcfs"));
  std::vector<std::string> labels =
      absl::StrSplit(linked, '\n', absl::SkipEmpty());
  ASSERT_THAT(labels, Not(IsEmpty()));
  EXPECT_THAT(
      RefusedInModule(
          labels, side == "kernel" ? ModuleSide::kKernel : ModuleSide::kDcfs,
          licences),
      IsEmpty());
}

}  // namespace
}  // namespace dcfs
