// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/licence_checks.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "checks/source_tree.h"
#include "gmock/gmock.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;
using ::testing::StartsWith;

constexpr std::string_view kText = "abc";
constexpr std::string_view kHash =
    "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";

std::vector<std::string> Copies(std::string_view rows,
                                SourceTree::Files files) {
  files["tools/carried_copies.txt"] = rows;
  return TextsOfRealRules(CarriedCopies(SourceTree(files)));
}

// What the check says of tools/up.c with the fields `fields` in its row.
std::vector<std::string> Copy(std::string_view fields, std::string_view text) {
  return Copies(absl::StrCat("tools/up.c | ", fields, "\n"),
                {{"tools/up.c", std::string(text)}});
}

TEST(CarriedCopies, WantsAnUnmodifiedCopyToHaveItsHash) {
  std::string fields = absl::StrCat("unmodified | x of y | v1 | ", kHash);
  EXPECT_THAT(Copy(fields, kText), IsEmpty());
  EXPECT_THAT(Copy(fields, "abd"),
              ElementsAre(StartsWith("tools/up.c: is listed unmodified but its "
                                     "sha256 is ")));
  EXPECT_THAT(Copies(absl::StrCat("tools/up.c | ", fields, "\n"),
                     {{"tools/up.c", std::nullopt}}),
              ElementsAre(HasSubstr("its bytes were not read")));
}

TEST(CarriedCopies, HoldsNoOtherCopyToAHash) {
  EXPECT_THAT(Copy(absl::StrCat("modified | x | v1 | ", kHash), "abd"),
              IsEmpty());
  EXPECT_THAT(Copy("ours | - | - | -", "abd"), IsEmpty());
}

TEST(CarriedCopies, WantsEachFieldOfARow) {
  EXPECT_THAT(Copy(absl::StrCat("vendored | x | y | ", kHash), kText),
              ElementsAre(HasSubstr("has status `vendored`")));
  EXPECT_THAT(Copy(absl::StrCat("unmodified | - | v1 | ", kHash), kText),
              ElementsAre(HasSubstr("has no upstream")));
  EXPECT_THAT(Copy(absl::StrCat("unmodified | | v1 | ", kHash), kText),
              ElementsAre(HasSubstr("has no upstream")));
  EXPECT_THAT(Copy(absl::StrCat("modified | x | - | ", kHash), kText),
              ElementsAre(HasSubstr("has no pin")));
  EXPECT_THAT(Copy(absl::StrCat("modified | x | | ", kHash), kText),
              ElementsAre(HasSubstr("has no pin")));
  EXPECT_THAT(Copy("modified | x | v1 | none", kText),
              ElementsAre(HasSubstr("has `none` for the upstream sha256")));
  EXPECT_THAT(Copy("ours", kText),
              ElementsAre(HasSubstr("has the row `tools/up.c | ours`")));
}

TEST(CarriedCopies, WantsOneRowForAFileThatIsThere) {
  EXPECT_THAT(Copies("tools/up.c | ours | - | - | -\n", {}),
              ElementsAre(HasSubstr("tools/up.c: is listed in "
                                    "tools/carried_copies.txt but is not a "
                                    "tracked file")));
  EXPECT_THAT(Copies("tools/up.c | ours | - | - | -\n"
                     "tools/up.c | ours | - | - | -\n",
                     {{"tools/up.c", ""}}),
              ElementsAre(HasSubstr("tools/up.c: has two rows")));
}

TEST(CarriedCopies, WantsARowForSourcesThatMayBeCopied) {
  EXPECT_THAT(Copies("", {{"test/qemu/new.c", ""},
                          {"third_party/x/new.c", ""},
                          {"third_party/x/new.cc", ""},
                          {"third_party/x/new.h", ""},
                          {"tools/new.c", ""}}),
              AllOf(SizeIs(5),
                    Each(HasSubstr("is a C or C++ source file with no row"))));
  EXPECT_THAT(Copies("", {{"dcfs/x.c", ""},
                          {"docs/x.c", ""},
                          {"test/qemu/guest/new.cc", ""},
                          {"test/qemu/guest/new.h", ""},
                          {"third_party/x/BUILD.bazel", ""},
                          {"tools/new.cc", ""},
                          {"tools/new.h", ""}}),
              IsEmpty());
}

TEST(CarriedCopies, WantsTheManifest) {
  EXPECT_THAT(TextsOfRealRules(CarriedCopies(SourceTree({}))),
              ElementsAre(HasSubstr("tools/carried_copies.txt: is missing")));
}

}  // namespace
}  // namespace dcfs
