// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/function_listing.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/style/canned_diagnostics.h"
#include "tools/style/tidy_output.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::IsEmpty;

constexpr std::string_view kFile = "dcfs/a.cc";

// The diagnostic `kind` of the listing at `line` and `column` of kFile.
std::string Listed(int line, int column, std::string_view kind,
                   std::string_view text) {
  return Diagnostic({.file = kFile, .line = line, .column = column},
                    "function", kind, text);
}

// The functions of `source` that the clang-tidy output `text` lists.
std::vector<FunctionExtent> Listing(std::string_view text,
                                    std::string_view source) {
  FunctionListing listing =
      ListFunctions(ParseTidyOutput(text).findings,
                    {{std::string(kFile), std::string(source)}});
  return listing[kFile];
}

FunctionExtent Extent(int first, int last, std::string_view name) {
  return {.first = first, .last = last, .name = std::string(name)};
}

TEST(ListFunctionsTest, ReadsTheThreeDiagnostics) {
  constexpr std::string_view kOpen =
      "absl::Status Backing::Open(const Path &p) {";
  std::string source = SourceFrom(3, {kOpen, "  struct Local {",
                                      "    int Get() const { return 1; }",
                                      "  };", "  return absl::OkStatus();", "}",
                                      "Foo(const Foo &) = default;",
                                      "int Last() { return 0; }"});
  std::string text = absl::StrCat(
      Definition(kFile, 3, kOpen),
      Listed(5, 5, "function_with_body", "    int Get() const { return 1; }"),
      Listed(5, 21, "function_body", "    int Get() const { return 1; }"),
      Listed(9, 1, "function_bodiless", "Foo(const Foo &) = default;"),
      Definition(kFile, 10, "int Last() { return 0; }"));
  EXPECT_THAT(Listing(text, source),
              ElementsAre(Extent(3, 8, "Backing::Open"), Extent(5, 5, "Get"),
                          Extent(9, 9, "Foo"), Extent(10, 10, "Last")));
}

TEST(ListFunctionsTest, AMacrosFunctionRunsToTheEndOfTheInvocation) {
  std::string source =
      SourceFrom(1, {"DEFINE_THING(Foo,", "             int x = 1;",
                     "             return x);", "int After() { return 2; }"});
  std::string text = absl::StrCat(
      Listed(1, 1, "function_with_body", "DEFINE_THING(Foo,"),
      Listed(1, 1, "function_body", "DEFINE_THING(Foo,"),
      Definition(kFile, 4, "int After() { return 2; }"));
  EXPECT_THAT(
      Listing(text, source),
      ElementsAre(Extent(1, 3, "DEFINE_THING"), Extent(4, 4, "After")));
}

TEST(ListFunctionsTest, BracesInCommentsAndLiteralsDoNotCount) {
  std::string source =
      SourceFrom(1, {"int F() {", "  // }", "  const char *s = \"}\"; /* } */",
                     "  auto r = R\"x(})x\"; char c = '}';", "  return 1;",
                     "}"});
  EXPECT_THAT(Listing(Definition(kFile, 1, "int F() {"), source),
              ElementsAre(Extent(1, 6, "F")));
}

TEST(ListFunctionsTest, AnImplicitFunctionAndABodilessMacroAreOneLine) {
  constexpr std::string_view kClass = "class Foo : public Bar {";
  constexpr std::string_view kTest = "TEST_F(Suite, Case) {";
  std::string source =
      SourceFrom(1, {kClass, "  int a_;", "};", kTest, "  int x = f(1);", "}"});
  std::string text = absl::StrCat(Listed(1, 1, "function_with_body", kClass),
                                  Listed(1, 1, "function_body", kClass),
                                  Listed(4, 1, "function_bodiless", kTest),
                                  Definition(kFile, 4, kTest));
  EXPECT_THAT(Listing(text, source),
              ElementsAre(Extent(1, 1, kClass), Extent(4, 4, "TEST_F"),
                          Extent(4, 6, "TEST_F")));
}

TEST(ListFunctionsTest, AMacroMayNameItsFunctionInItsArguments) {
  constexpr std::string_view kBackstop =
      "BACKSTOP(kSuite, int, unlinkat, (int d, int *p),";
  std::string source = SourceFrom(
      1, {kBackstop, "         (d, p))", "  A &operator=(const A &) =",
          "      delete;", "int After() { return 2; }"});
  std::string text = absl::StrCat(
      Listed(1, 1, "function_body", kBackstop),
      Listed(1, 28, "function_with_body", kBackstop),
      Listed(3, 3, "function_bodiless", "  A &operator=(const A &) ="),
      Definition(kFile, 5, "int After() { return 2; }"));
  EXPECT_THAT(Listing(text, source),
              ElementsAre(Extent(1, 2, "BACKSTOP"), Extent(3, 4, "operator="),
                          Extent(5, 5, "After")));
}

// TEST_P is a generated function and the test's own, begun at the same place:
// clang-tidy prints the diagnostic of their begin once, and the bodies are
// two, the macro's name and the `{`.
TEST(ListFunctionsTest, OneDiagnosticMayBeginTwoFunctions) {
  constexpr std::string_view kTest = "TEST_P(Suite, Case) {";
  std::string source = SourceFrom(1, {kTest, "  int x = f(1);", "}",
                                      "const struct {", "  int a;",
                                      "} kTable = {};"});
  std::string text = absl::StrCat(
      Listed(1, 1, "function_with_body", kTest),
      Listed(1, 1, "function_body", kTest),
      Listed(1, 21, "function_body", kTest),
      Listed(4, 14, "function_bodiless", "const struct {"));
  EXPECT_THAT(
      Listing(text, source),
      ElementsAre(Extent(1, 3, "TEST_P"), Extent(4, 4, "const struct {")));
}

TEST(ListFunctionsTest, AFunctionWithNoBodyEndsBeforeTheNext) {
  std::string source =
      SourceFrom(1, {"int F()", "  TRY_BODY", "", "int After() { }"});
  std::string text =
      absl::StrCat(Listed(1, 1, "function_with_body", "int F()"),
                   Definition(kFile, 4, "int After() { }"));
  EXPECT_THAT(Listing(text, source),
              ElementsAre(Extent(1, 3, "F"), Extent(4, 4, "After")));
}

TEST(ListFunctionsTest, NamesAnOperatorADestructorAndALineWithNoCall) {
  std::string source = SourceFrom(1, {"bool operator==(const A &a) { }",
                                      "Foo::~Foo() { }",
                                      "template <class T> auto f = [] { };"});
  std::string text = absl::StrCat(
      Definition(kFile, 1, "bool operator==(const A &a) { }"),
      Definition(kFile, 2, "Foo::~Foo() { }"),
      Definition(kFile, 3, "template <class T> auto f = [] { };"));
  EXPECT_THAT(
      Listing(text, source),
      ElementsAre(Extent(1, 1, "operator=="), Extent(2, 2, "Foo::~Foo"),
                  Extent(3, 3, "template <class T> auto f = [] { };")));
}

TEST(ListFunctionsTest, AFileWithNoSourceHasNone) {
  EXPECT_THAT(ListFunctions(
                  ParseTidyOutput(Definition(kFile, 1, "int F() {")).findings,
                  {}),
              IsEmpty());
}

TEST(EnclosingFunctionTest, IsTheInnermost) {
  FunctionListing functions = {
      {"dcfs/a.cc",
       {Extent(1, 40, "Outer"), Extent(10, 20, "Outer::Inner")}}};
  EXPECT_THAT(EnclosingFunction(functions, "dcfs/a.cc", 15),
              Eq("Outer::Inner"));
  EXPECT_THAT(EnclosingFunction(functions, "dcfs/a.cc", 30), Eq("Outer"));
  EXPECT_THAT(EnclosingFunction(functions, "dcfs/a.cc", 50), Eq(kFileScope));
  EXPECT_THAT(EnclosingFunction(functions, "dcfs/b.cc", 15), Eq(kFileScope));
}

}  // namespace
}  // namespace dcfs
