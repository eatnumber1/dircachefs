// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The catalogue that catalogue.bzl makes of the fixtures, which is linked here,
// and what makes it. That of the tree is tree_catalogue_test's.
#include "tools/helpers/catalogue.h"

#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/helpers/declared_helpers.h"
#include "tools/helpers/helper.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::FieldsAre;
using ::testing::HasSubstr;

// The catalogue that catalogue.bzl made of the second of two targets: with it
// the header of the first, which is there once though both have it.
TEST(CatalogueTest, IsOfTheHeadersOfATargetAndOfItsDependencies) {
  EXPECT_THAT(CatalogueLines(),
              ElementsAre("tools/helpers/testdata/first.h\t9\t"
                          "dcfs::FirstFixture\tinline int FirstFixture()\t"
                          "The first of the \"fixtures\".\t"
                          "//tools/helpers:first",
                          "tools/helpers/testdata/second.h\t10\t"
                          "dcfs::SecondFixture\tinline int SecondFixture()\t\t"
                          "//tools/helpers:second"));
}

// `line` is where the name stands.
std::string Declared(int line, std::string_view name,
                     std::string_view signature,
                     std::string_view summary = "") {
  return absl::StrJoin(
      std::make_tuple("d.h", line, name, signature, summary, "//d"), "\t");
}

TEST(DeclaredHelpersTest, AreThePublicDeclarationsOfTheHeader) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<Helper> helpers,
      DeclaredHelpers(
          "d.h", "//d",
          {"clang++", "-std=c++20", "-fsyntax-only", "-I.", "-x", "c++-header",
           "tools/helpers/testdata/declarations.h.in"}));
  std::string text = FormatHelpers(helpers);
  std::vector<std::string> lines =
      absl::StrSplit(text, '\n', absl::SkipEmpty());
  EXPECT_THAT(
      lines,
      ElementsAre(
          Declared(9, "FIXTURE_TWICE", "#define FIXTURE_TWICE(value, ...)",
                   "Doubles it."),
          Declared(10, "FIXTURE_SIZE", "#define FIXTURE_SIZE"),
          Declared(16, "outer::Base", "class Base"),
          Declared(19, "outer::Base::Area", "virtual int Area() const = 0"),
          Declared(27, "outer::Add",
                   "int Add(int left, int right = FIXTURE_SIZE)",
                   "Adds two numbers, e.g. one and one."),
          Declared(34, "outer::Undocumented", "int Undocumented()"),
          Declared(35, "outer::AfterTheComment", "int AfterTheComment()"),
          Declared(39, "outer::Checked", "int Checked()", "Has an attribute."),
          Declared(44, "outer::Greater",
                   "template <typename T> T Greater(const T &a, const T &b)",
                   "The greater."),
          Declared(55, "outer::Shape", "class Shape final : public Base",
                   "A shape of things."),
          Declared(65, "outer::Shape::size", "int size() const",
                   "How large it is."),
          Declared(67, "outer::Shape::Square", "static Shape Square(int size)"),
          Declared(69, "outer::Shape::Kind", "enum class Kind"),
          Declared(80, "outer::Box", "template <typename T> struct Box"),
          Declared(82, "outer::Box::Take", "T Take() &&"),
          Declared(87, "outer::Number", "using Number = int"),
          Declared(89, "outer::Boxed",
                   "template <typename T> using Boxed = Box<T>"),
          Declared(91, "outer::Small",
                   "template <typename T> concept Small = sizeof(T) <= "
                   "FIXTURE_SIZE"),
          Declared(96, "outer::CFunction", "int CFunction(void)")));
}

// A header without a comment, whose class has an attribute in another header.
TEST(DeclaredHelpersTest, AreThoseOfAHeaderWithoutAComment) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("headers"));
  std::string header = absl::StrCat(directory, "/d.h");
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(directory, "/later.h"),
                              "class [[deprecated]] Later;\n"),
              IsOk());
  ASSERT_THAT(ScriptWriteFile(header,
                              "#include \"later.h\"\n"
                              "#define SAME(value) value\n"
                              "class Later {};\n"
                              "enum { kUnnamed };\n"
                              "int Broken(\n"
                              "    int line);\n"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<Helper> helpers,
                       DeclaredHelpers("d.h", "//d",
                                       {"clang++", "-fsyntax-only", "-x",
                                        "c++-header", header}));
  EXPECT_EQ(FormatHelpers(helpers),
            absl::StrCat(Declared(2, "SAME", "#define SAME(value)"), "\n",
                         Declared(3, "Later", "class Later"), "\n",
                         Declared(5, "Broken", "int Broken(int line)"), "\n"));
}

TEST(DeclaredHelpersTest, AHeaderThatDoesNotCompileIsAnError) {
  EXPECT_THAT(
      DeclaredHelpers("a.h", "//a", {"clang++", "-fsyntax-only", "no_such.h"}),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("no_such.h")));
}

TEST(ProgramsTest, SayHowTheyAreCalledAndWhatIsWrong) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("programs"));
  std::string out = absl::StrCat(directory, "/out");
  std::string bad = absl::StrCat(directory, "/bad");
  ASSERT_THAT(ScriptWriteFile(bad, "bad\n"), IsOk());

  std::string declared = ScriptPathFromEnv("DECLARED_HELPERS");
  EXPECT_THAT(RunScript(declared, {out, "a.h", "//a"}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("usage: "))));
  EXPECT_THAT(RunScript(declared, {out, "a.h", "//a", "clang++",
                                   "-fsyntax-only", "no_such.h"}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("clang refuses "))));

  std::string source = ScriptPathFromEnv("CATALOGUE_SOURCE");
  EXPECT_THAT(RunScript(source, {out}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("usage: "))));
  EXPECT_THAT(RunScript(source, {out, bad}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("not a helper: bad"))));
  EXPECT_THAT(RunScript(source, {out, absl::StrCat(directory, "/none")}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("/none"))));
}

// What the actions of catalogue.bzl do, one after the other: a header that two
// targets have is there once.
TEST(ProgramsTest, MakeASourceOfWhatAHeaderDeclares) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("made"));
  std::string one = absl::StrCat(directory, "/one");
  std::string two = absl::StrCat(directory, "/two");
  std::string source = absl::StrCat(directory, "/source.cc");
  std::string declared = ScriptPathFromEnv("DECLARED_HELPERS");
  for (const std::string &out : {one, two}) {
    ASSERT_THAT(
        RunScript(declared,
                  {out, "f.h", absl::StrCat("//", out.substr(out.size() - 3)),
                   "clang++", "-fsyntax-only", "-x", "c++-header",
                   "tools/helpers/testdata/first.h"}),
        IsOkAndHolds(FieldsAre(0, "")));
  }
  ASSERT_THAT(
      RunScript(ScriptPathFromEnv("CATALOGUE_SOURCE"), {source, two, one}),
      IsOkAndHolds(FieldsAre(0, "")));
  EXPECT_THAT(
      ScriptReadFile(source),
      IsOkAndHolds(HasSubstr(
          "kLines[] = {\n"
          "    \"f.h\\t9\\tdcfs::FirstFixture\\tinline int FirstFixture()"
          "\\tThe first of the \\\"fixtures\\\".\\t//one\"sv,\n"
          "};\n")));
}

TEST(ProgramsTest, HelpersSearchesTheCatalogueItIsLinkedWith) {
  std::string helpers = ScriptPathFromEnv("HELPERS");
  EXPECT_THAT(RunScript(helpers, {"search", "second"}),
              IsOkAndHolds(FieldsAre(0, HasSubstr("dcfs::SecondFixture  "))));
  EXPECT_THAT(RunScript(helpers, {}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("usage: helpers search "))));
}

}  // namespace
}  // namespace dcfs
