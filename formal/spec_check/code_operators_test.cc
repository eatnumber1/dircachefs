// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Each operator of the models whose name ends in Code models a step of dcfs's
// C++ and says which, in the comment directly above it:
//
//   \* Models: dcfs/FILE.cc Class::Method
//
// The file has to define that function. An operator that names none yet is a
// row of tools/model_code_ops_unnamed.txt, which only shrinks.
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr std::string_view kUnnamed = "tools/model_code_ops_unnamed.txt";

// The text of files, by their paths.
using Files = absl::btree_map<std::string, std::string>;

// A function that an operator models.
struct Modelled {
  std::string file;
  std::string function;
};

struct CodeOperator {
  std::string name;
  std::vector<Modelled> models;
};

std::vector<CodeOperator> CodeOperators(std::string_view module) {
  static const absl::NoDestructor<RE2> kOperator(R"((\w*Code)\b[^=]*==.*)");
  static const absl::NoDestructor<RE2> kModels(
      R"(\\\*\s*Models:\s*(\S+)\s+(\S+)\s*)");
  std::vector<CodeOperator> operators;
  // What the comment that ends above the line names.
  std::vector<Modelled> models;
  for (std::string_view line : absl::StrSplit(module, '\n')) {
    Modelled modelled;
    std::string name;
    if (RE2::FullMatch(line, *kModels, &modelled.file, &modelled.function)) {
      models.push_back(modelled);
    } else if (!line.starts_with("\\*")) {
      if (RE2::FullMatch(line, *kOperator, &name)) {
        operators.push_back({.name = name, .models = models});
      }
      models.clear();
    }
  }
  return operators;
}

// Whether `source` defines the function: a line has its name and a parenthesis
// at its start or after a return type. A call is indented, or follows `return`
// or a `=`.
bool Defines(std::string_view source, std::string_view function) {
  static const absl::NoDestructor<RE2> kReturn(R"(return\b)");
  RE2 definition(absl::StrCat(R"((?m)^((?:[A-Za-z_][^\n;=(]*[\s*&])?)",
                              RE2::QuoteMeta(function), R"(\s*\())"));
  std::string line;
  while (RE2::FindAndConsume(&source, definition, &line)) {
    if (!RE2::PartialMatch(line, *kReturn)) return true;
  }
  return false;
}

// The rows of the list. One that stands twice is a problem.
absl::btree_set<std::string> UnnamedRows(std::string_view unnamed,
                                         std::vector<std::string> &problems) {
  absl::btree_set<std::string> rows;
  for (std::string_view row : absl::StrSplit(unnamed, '\n')) {
    if (row.empty() || row.starts_with('#')) continue;
    if (!rows.emplace(row).second) {
      problems.push_back(absl::StrCat(kUnnamed, ": the row `", row,
                                      "` stands twice; fix: delete one"));
    }
  }
  return rows;
}

// Adds what is wrong with the functions that the operator `key` names.
void AddModelledProblems(std::string_view key,
                         const std::vector<Modelled> &models,
                         const Files &sources,
                         std::vector<std::string> &problems) {
  for (const auto &[file, function] : models) {
    auto source = sources.find(file);
    if (source != sources.end() && Defines(source->second, function)) continue;
    problems.push_back(absl::StrCat(
        key, " models ", function, ", which ", file,
        source == sources.end() ? ", no source file of dcfs, cannot define"
                                : " does not define",
        "; fix: correct its `\\* Models:` line"));
  }
}

std::vector<std::string> CodeOperatorProblems(const Files &modules,
                                              const Files &sources,
                                              std::string_view unnamed) {
  std::vector<std::string> problems;
  absl::btree_set<std::string> rows = UnnamedRows(unnamed, problems);
  for (const auto &[path, text] : modules) {
    for (const auto &[name, models] : CodeOperators(text)) {
      std::string key = absl::StrCat(path, ":", name);
      bool listed = rows.erase(key) != 0;
      if (models.empty() && !listed) {
        problems.push_back(absl::StrCat(
            key,
            " names no function, and models a step of dcfs; fix: add the "
            "comment line `\\* Models: dcfs/FILE.cc Class::Method` directly "
            "above it"));
      }
      if (!models.empty() && listed) {
        problems.push_back(absl::StrCat(kUnnamed, ": ", key,
                                        " names a function now; fix: delete "
                                        "the row"));
      }
      AddModelledProblems(key, models, sources, problems);
    }
  }
  for (const std::string &row : rows) {
    problems.push_back(absl::StrCat(kUnnamed, ": the row `", row,
                                    "` is no FILE:OPERATOR of the models; "
                                    "fix: delete the row"));
  }
  return problems;
}

// The problems of one module over a source that defines A::Run.
std::vector<std::string> Problems(std::string_view module,
                                  std::string_view unnamed = "") {
  return CodeOperatorProblems(
      {{"formal/m.tla", std::string(module)}},
      {{"dcfs/a.cc", "int A::Run(int x) {\n  return x;\n}\n"}},
      absl::StrCat("# shrink-only: lines\n", unnamed));
}

constexpr std::string_view kNoFunction = "\\* A comment.\nFooCode(x) == x\n";

TEST(CodeOperatorsTest, AnOperatorNamesFunctionsThatExist) {
  EXPECT_THAT(Problems("\\* Models: dcfs/a.cc A::Run\nFooCode(x) == x\n"),
              IsEmpty());
  // Each line is checked.
  EXPECT_THAT(Problems("\\* Models: dcfs/a.cc A::Run\n"
                       "\\* Models: dcfs/a.cc A::Gone\nFooCode == TRUE\n"),
              ElementsAre("formal/m.tla:FooCode models A::Gone, which "
                          "dcfs/a.cc does not define; fix: correct its "
                          "`\\* Models:` line"));
  EXPECT_THAT(Problems("\\* Models: dcfs/zz.cc A::Run\nFooCode == TRUE\n"),
              ElementsAre(HasSubstr("dcfs/zz.cc, no source file of dcfs")));
}

TEST(CodeOperatorsTest, AnOperatorThatNamesNoneIsListed) {
  EXPECT_THAT(Problems(kNoFunction),
              ElementsAre("formal/m.tla:FooCode names no function, and models "
                          "a step of dcfs; fix: add the comment line "
                          "`\\* Models: dcfs/FILE.cc Class::Method` directly "
                          "above it"));
  EXPECT_THAT(Problems(kNoFunction, "formal/m.tla:FooCode\n"), IsEmpty());
  // One beside a listed one is not.
  EXPECT_THAT(Problems(absl::StrCat(kNoFunction, "NewCode == TRUE\n"),
                       "formal/m.tla:FooCode\n"),
              ElementsAre(HasSubstr("formal/m.tla:NewCode names no")));
  // The line has to be in the comment directly above.
  EXPECT_THAT(Problems("\\* Models: dcfs/a.cc A::Run\n\nFooCode == TRUE\n"),
              ElementsAre(HasSubstr("names no function")));
}

TEST(CodeOperatorsTest, TheListHasNoRowTooMany) {
  constexpr std::string_view kRow = "formal/m.tla:FooCode\n";
  EXPECT_THAT(Problems("\\* Models: dcfs/a.cc A::Run\nFooCode == 1\n", kRow),
              ElementsAre(HasSubstr("names a function now")));
  EXPECT_THAT(Problems(kNoFunction, absl::StrCat(kRow, kRow)),
              ElementsAre(HasSubstr("stands twice")));
  EXPECT_THAT(
      Problems(kNoFunction, absl::StrCat(kRow, "formal/m.tla:GoneCode\n")),
      ElementsAre(HasSubstr("the row `formal/m.tla:GoneCode` is no")));
  EXPECT_THAT(Problems(kNoFunction, absl::StrCat(kRow, "FooCode\n")),
              ElementsAre(HasSubstr("the row `FooCode` is no")));
}

TEST(CodeOperatorsTest, ACallIsNoDefinition) {
  constexpr std::string_view kSource =
      "absl::Status\nQ::Go(int x) {\n  return Helper(1);\n}\n"
      "static int Second(int x) {\n  Helper(2);\n  y = Q::Stop(1);\n}\n"
      "return Helper(3);\nint z = Helper(4);\n";
  EXPECT_TRUE(Defines(kSource, "Q::Go"));
  EXPECT_TRUE(Defines(kSource, "Second"));
  EXPECT_FALSE(Defines(kSource, "Helper"));
  EXPECT_FALSE(Defines(kSource, "Q::Stop"));
  EXPECT_FALSE(Defines(kSource, "Go"));
}

// The files whose paths the variable has.
absl::StatusOr<Files> ReadFiles(std::string_view variable,
                                std::string_view suffix = "") {
  Files files;
  std::string paths = ScriptEnv(variable);
  for (std::string_view path : absl::StrSplit(paths, ' ')) {
    if (!path.ends_with(suffix)) continue;
    ASSIGN_OR_RETURN(files[path], ScriptReadFile(path));
  }
  return files;
}

TEST(CodeOperatorsTest, TheOperatorsOfTheModelsNameTheirFunctions) {
  ASSERT_OK_AND_ASSIGN(Files modules, ReadFiles("MODEL_FILES", ".tla"));
  ASSERT_OK_AND_ASSIGN(Files sources, ReadFiles("SOURCES"));
  ASSERT_OK_AND_ASSIGN(std::string unnamed,
                       ScriptReadFile(ScriptPathFromEnv("UNNAMED")));
  EXPECT_THAT(CodeOperatorProblems(modules, sources, unnamed), IsEmpty());
}

}  // namespace
}  // namespace dcfs
