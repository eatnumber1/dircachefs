// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The pinned SQLite source tree is the release the BCR amalgamation is.
//
// @sqlite_src (third_party/sqlite_src/README.md) builds the test fixture and
// @sqlite is dcfs's own SQLite: two repositories on purpose, whose pins only
// this test ties together. The tree's manifest.uuid ($MANIFEST_UUID) is the
// hash of its check-in, and the amalgamation's SQLITE_SOURCE_ID, which
// $SOURCE_ID prints, ends with the hash of its own.
#include <string>
#include <string_view>

#include "absl/base/no_destructor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

// Why the two do not agree, or empty when they do. An empty or malformed input
// is a reason, never agreement.
std::string Problem(std::string_view manifest_uuid,
                    std::string_view source_id) {
  static const absl::NoDestructor<RE2> kUuid(R"(\s*([0-9a-f]{64})\s*)");
  static const absl::NoDestructor<RE2> kSourceId(
      R"(\s*\S+\s+\S+\s+([0-9a-f]{64})\s*)");
  std::string tree;
  if (!RE2::FullMatch(manifest_uuid, *kUuid, &tree)) {
    return absl::StrCat("manifest.uuid is not a hash of 64 digits: ",
                        manifest_uuid);
  }
  std::string amalgamation;
  if (!RE2::FullMatch(source_id, *kSourceId, &amalgamation)) {
    return absl::StrCat("SQLITE_SOURCE_ID is not a date, a time and a hash: ",
                        source_id);
  }
  if (tree == amalgamation) return "";
  return absl::StrCat("the tree is ", tree, " and the amalgamation ",
                      amalgamation);
}

constexpr std::string_view kHash =
    "bf7c7f30031888f4e796e429ab3978879485813aaca6f641c7b33e4e09459bcc";
constexpr std::string_view kDate = "2026-07-24 19:02:57 ";

TEST(ProblemTest, TheSameHashAgrees) {
  EXPECT_EQ(Problem(absl::StrCat(kHash, "\n"), absl::StrCat(kDate, kHash)), "");
}

TEST(ProblemTest, AnotherHashDoesNot) {
  EXPECT_THAT(Problem("0000000000000000000000000000000000000000000000000000000"
                      "000000000",
                      absl::StrCat(kDate, kHash)),
              HasSubstr("and the amalgamation"));
}

TEST(ProblemTest, WhatIsNoHashDoesNotAgree) {
  std::string good = absl::StrCat(kDate, kHash);
  for (std::string_view uuid : {"", "\n", "abc"}) {
    EXPECT_THAT(Problem(uuid, good), Not(IsEmpty())) << uuid;
  }
  for (const std::string &source_id : {std::string(), std::string("garbage"),
                                       absl::StrCat("2026-07-24 ", kHash)}) {
    EXPECT_THAT(Problem(kHash, source_id), Not(IsEmpty())) << source_id;
  }
}

TEST(PinnedTreeTest, IsTheAmalgamationsRelease) {
  ASSERT_OK_AND_ASSIGN(std::string uuid,
                       ScriptReadFile(ScriptPathFromEnv("MANIFEST_UUID")));
  ASSERT_OK_AND_ASSIGN(ScriptOutcome source_id,
                       RunScript(ScriptPathFromEnv("SOURCE_ID"), {}));
  ASSERT_EQ(source_id.exit_code, 0) << source_id.output;
  EXPECT_EQ(Problem(uuid, source_id.output), "");
}

}  // namespace
}  // namespace dcfs
