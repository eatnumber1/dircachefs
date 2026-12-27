// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/licence_checks.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;
using ::testing::StartsWith;

constexpr std::string_view kAllowed = R"(# id | reason
PolyForm-Noncommercial-1.0.0 | ours
MIT | copied permissive code
GPL-2.0-only | test-only patches
MIT OR GPL-2.0 | a BPF program
(GPL-2.0-only WITH Linux-syscall-note) OR MIT | with parentheses
)";

std::string Header(std::string_view licence) {
  return absl::StrCat("// SPDX-License-", "Identifier: ", licence, "\n");
}

// What the check says of a file with the header of `licence`, of which `row`
// is the row in the list of files that are not under our licence.
std::vector<std::string> Licence(std::string_view licence,
                                 std::string_view row = "") {
  return TextsOfRealRules(SpdxLicenses(
      SourceTree({{"tools/licenses_allowed.txt", std::string(kAllowed)},
                  {"tools/third_party_files.txt", std::string(row)},
                  {"dcfs/x.c", Header(licence)}})));
}

TEST(SpdxLicenses, WantsAHeader) {
  EXPECT_THAT(
      TextsOfRealRules(SpdxLicenses(
          SourceTree({{"dcfs/x.cc", "int x;\n"}, {"dcfs/y.cc", ""}}))),
      ElementsAre(StartsWith("dcfs/x.cc: has no SPDX-License-Identifier"),
                  StartsWith("dcfs/y.cc: has no SPDX-License-Identifier")));
}

TEST(SpdxLicenses, TakesOursWithoutARow) {
  EXPECT_THAT(Licence("PolyForm-Noncommercial-1.0.0"), IsEmpty());
}

TEST(SpdxLicenses, WantsARowWithTheLicenceForAnother) {
  EXPECT_THAT(Licence("MIT"),
              ElementsAre(HasSubstr("dcfs/x.c: is MIT but is not listed")));
  EXPECT_THAT(Licence("MIT", "dcfs/x.c | MIT | shipped | copied\n"), IsEmpty());
  EXPECT_THAT(Licence("MIT", "dcfs/x.c | ISC | shipped | copied\n"),
              ElementsAre(HasSubstr("dcfs/x.c: is MIT, listed as ISC")));
  EXPECT_THAT(Licence("MIT", "dcfs/x.c\n"),
              ElementsAre(HasSubstr("dcfs/x.c: is MIT, listed as ")));
}

TEST(SpdxLicenses, WantsCopyleftForTestsAlone) {
  for (std::string_view licence :
       {"GPL-2.0-only", "MIT OR GPL-2.0",
        "(GPL-2.0-only WITH Linux-syscall-note) OR MIT"}) {
    EXPECT_THAT(Licence(licence, absl::StrCat("dcfs/x.c | ", licence,
                                              " | test-only | a patch\n")),
                IsEmpty())
        << licence;
    EXPECT_THAT(Licence(licence, absl::StrCat("dcfs/x.c | ", licence,
                                              " | build | a patch\n")),
                ElementsAre(HasSubstr(absl::StrCat(
                    "is ", licence, " and must have role test-only"))));
  }
}

TEST(SpdxLicenses, ReadsTheWholeExpression) {
  EXPECT_THAT(Licence("MIT OR GPL-2.0", "dcfs/x.c | MIT | test-only | ours\n"),
              ElementsAre(HasSubstr("is MIT OR GPL-2.0, listed as MIT")));
}

TEST(SpdxLicenses, WantsALicenceThatIsAllowed) {
  EXPECT_THAT(
      Licence("AGPL-3.0-only", "dcfs/x.c | AGPL-3.0-only | test-only | x\n"),
      ElementsAre(HasSubstr("is under AGPL-3.0-only, which "
                            "tools/licenses_allowed.txt does not allow")));
}

TEST(SpdxLicenses, ReadsTheLineAfterAShebang) {
  constexpr std::string_view kOurs = "PolyForm-Noncommercial-1.0.0";
  std::string shebang = absl::StrCat("#", "!/bin/sh\n");
  EXPECT_THAT(
      TextsOfRealRules(SpdxLicenses(SourceTree(
          {{"tools/licenses_allowed.txt", std::string(kAllowed)},
           {"tools/x.sh", absl::StrCat(shebang, Header(kOurs))},
           {"tools/y.sh", absl::StrCat(shebang, "# none\n", Header(kOurs))},
           {"tools/z.sh", absl::StrCat("# none\n", Header(kOurs))}}))),
      ElementsAre(StartsWith("tools/y.sh: has no"),
                  StartsWith("tools/z.sh: has no")));
}

TEST(SpdxLicenses, ReadsSourcesThatAreNoFixtureAndNoCopy) {
  EXPECT_THAT(TextsOfRealRules(SpdxLicenses(
                  SourceTree({{"docs/x.md", "none\n"},
                              {"tools/style_matchers/bad.cc", "none\n"},
                              {"tools/mutation/fixture.cc", "none\n"},
                              {"dcfs/testdata/y.cc", "none\n"},
                              {"tools/a_fixtures/y.cc", "none\n"},
                              {"dcfs/not_read.cc", std::nullopt},
                              {"tools/carried_copies.txt",
                               "tools/up.c | unmodified | x | y | z\n"
                               "tools/mod.c | modified | x | y | z\n"},
                              {"tools/up.c", "none\n"},
                              {"tools/mod.c", "none\n"},
                              {"BUILD", "none\n"},
                              {"test/qemu/guest/init", "none\n"},
                              {"tools/.clang-tidy", "none\n"},
                              {"tools/z.py", "none\n"}}))),
              ElementsAre(StartsWith("BUILD: has no"),
                          StartsWith("test/qemu/guest/init: has no"),
                          StartsWith("tools/.clang-tidy: has no"),
                          StartsWith("tools/mod.c: has no"),
                          StartsWith("tools/z.py: has no")));
}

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
