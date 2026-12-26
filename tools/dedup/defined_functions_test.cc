// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/dedup/defined_functions.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/dedup/similar_functions.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::FieldsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Matcher;

constexpr std::string_view kSource =
    "tools/dedup/testdata/functions_fixture.cc";
constexpr std::string_view kHeader = "tools/dedup/testdata/functions_fixture.h";

std::vector<std::string> Compile(std::string_view source) {
  return {"clang++", "-std=c++20", "-fsyntax-only", "-I.", std::string(source)};
}

Matcher<FunctionTokens> Defined(std::string_view path, int first_line,
                                int last_line, std::string_view name,
                                std::string_view tokens) {
  std::vector<std::string> words = absl::StrSplit(tokens, ' ');
  return FieldsAre(path, first_line, last_line, name, ElementsAreArray(words));
}

TEST(DefinedFunctionsTest, AreThoseOfTheSourceAndItsHeaders) {
  EXPECT_THAT(
      DefinedFunctions(Compile(kSource)),
      IsOkAndHolds(ElementsAre(
          Defined(kHeader, 7, 7, "InHeader", "{ return NUM ; }"),
          Defined(kSource, 11, 14, "outer::(anonymous namespace)::Literals",
                  "{ const char * ID = STR ; return ID + NUM + CHR + ( ID == "
                  "nullptr ? NUM : ID ( NUM ) ) ; }"),
          Defined(kSource, 16, 16, "outer::(anonymous namespace)::Declared",
                  "{ return ID ; }"),
          Defined(kSource, 22, 22, "outer::Record::Record", "{ }"),
          Defined(kSource, 27, 30, "outer::Record::Sum",
                  "{ auto ID = [ ] ( int ID ) { return NUM * ID ; } ; return "
                  "ID ( ID ) ; }"),
          Defined(kSource, 33, 35, "outer::Same", "{ return ID ; }"),
          Defined(kSource, 37, 37, "outer::Use",
                  "{ return ID < int > ( ID ( NUM ) ) + ID < long > ( NUM ) + "
                  "ID ( NUM ) . ID ( ) ; }"),
          Defined(
              kSource, 39, 42, "outer::Qualified",
              "{ int ID * ID = & ID ; return ID ( ) + ID ( NUM ) .* ID ; }"),
          Defined(kSource, 50, 50, "Suite_Name_Test", "{ ID ( ) ; }"))));
}

TEST(IsOursTest, IsWhatGitKeeps) {
  EXPECT_TRUE(IsOurs("tools/dedup/a.cc"));
  EXPECT_TRUE(IsOurs("tools/external/a.cc"));
  EXPECT_FALSE(IsOurs("/usr/include/stdio.h"));
  EXPECT_FALSE(IsOurs("external/abseil-cpp+/absl/numeric/bits.h"));
  EXPECT_FALSE(IsOurs("bazel-out/k8-fastbuild/bin/tools/dedup/a.h"));
}

TEST(DefinedFunctionsTest, AFileOutsideTheRepositoryHasNone) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("outside"));
  std::string source = absl::StrCat(directory, "/a.cc");
  ASSERT_THAT(ScriptWriteFile(source, "int F() { return 1; }\n"), IsOk());
  EXPECT_THAT(DefinedFunctions(Compile(source)), IsOkAndHolds(IsEmpty()));
}

TEST(DefinedFunctionsTest, ASourceThatDoesNotCompileIsAnError) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("wrong"));
  std::string source = absl::StrCat(directory, "/wrong.cc");
  ASSERT_THAT(ScriptWriteFile(source, "int F() { return undeclared; }\n"),
              IsOk());
  EXPECT_THAT(DefinedFunctions(Compile(source)),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr(source)));
  EXPECT_THAT(DefinedFunctions(Compile("no_such_file.cc")),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no_such_file.cc")));
}

TEST(DefinedFunctionsProgramTest, WritesTheFunctions) {
  ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("program"));
  std::string out = absl::StrCat(directory, "/out");
  std::string program = ScriptPathFromEnv("DEFINED_FUNCTIONS");
  EXPECT_THAT(RunScript(program, {out, "clang++", "-std=c++20", "-fsyntax-only",
                                  "-I.", std::string(kSource)}),
              IsOkAndHolds(FieldsAre(0, "")));
  EXPECT_THAT(ScriptReadFile(out),
              IsOkAndHolds(HasSubstr(absl::StrCat(
                  kSource,
                  "\t16\t16\touter::(anonymous namespace)::Declared\t"
                  "{ return ID ; }\n"))));

  EXPECT_THAT(RunScript(program, {out}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("usage: "))));
  EXPECT_THAT(
      RunScript(program, {out, "clang++", "-fsyntax-only", "no_such.cc"}),
      IsOkAndHolds(FieldsAre(
          1, HasSubstr("clang refuses clang++ -fsyntax-only no_such.cc"))));
}

}  // namespace
}  // namespace dcfs
