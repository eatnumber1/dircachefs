// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The names a source uses of a header, on a small header with the shapes of
// xfsprogs' xfs_fs.h: each way to reach a name of it is seen.
#include "tools/licence_use/header_uses.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "clang/Frontend/FrontendAction.h"
#include "clang/Serialization/PCHContainerOperations.h"
#include "clang/Tooling/Tooling.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::StartsWith;

constexpr std::string_view kHeader =
    "// SPDX-License-Identifier: LGPL-2.1\n"
    "#ifndef GUARD\n"
    "#define GUARD\n"
    "typedef struct lib_time { int seconds; } lib_time_t;\n"
    "struct lib_stat {\n"
    "  unsigned long ino;\n"
    "  lib_time_t when;\n"
    "  struct { int inner; } nested;\n"
    "  unsigned gen;\n"
    "};\n"
    "struct lib_request { struct lib_stat *buffer; };\n"
    "typedef struct { int first; } lib_unnamed_t;\n"
    "enum lib_mode { LIB_MODE_ONE = 1 };\n"
    "#define LIB_NUMBER 7\n"
    "#define LIB_CALL (sizeof(struct lib_request) + LIB_NUMBER)\n"
    "#define LIB_SHIFT(x) \\\n"
    "  ((x) << 9)\n"
    "#define LIB_HIDDEN lib_hidden()\n"
    "static inline int lib_hidden(void) { return 1; }\n"
    "static inline int\n"
    "lib_gen(const struct lib_stat *s)\n"
    "{\n"
    "  return (int)s->gen;\n"
    "}\n"
    "static inline int lib_outer(void) { return lib_hidden() + LIB_SHIFT(1); "
    "}\n"
    "int lib_linked(void);\n"
    "extern int lib_table;\n"
    "enum { LIB_UNNAMED = 1 };\n"
    "#ifdef __cplusplus\n"
    "struct lib_class { int Get() const { return 1; } };\n"
    "#endif\n"
    "#endif\n";

using Files = clang::tooling::FileContentMappings;

HeaderUseRows RowsOf(
    absl::FunctionRef<std::unique_ptr<clang::FrontendAction>(HeaderUseRows &)>
        action,
    std::string_view code, const Files &files) {
  HeaderUseRows rows;
  EXPECT_TRUE(clang::tooling::runToolOnCodeWithArgs(
      action(rows), std::string(code), {"-std=c++20", "-isystem", "inc"},
      "use.cc", "header_uses_test",
      std::make_shared<clang::PCHContainerOperations>(), files))
      << code;
  return rows;
}

HeaderUseRows Rows(std::string_view code) {
  return RowsOf(HeaderUsesAction,
                absl::StrCat("#include <lib/lib_fs.h>\n", code),
                {{"inc/lib/lib_fs.h", std::string(kHeader)}});
}

// The `uses` rows of `code`, as `KIND | NAME | LINES`.
std::vector<std::string> Uses(std::string_view code) {
  std::vector<std::string> uses;
  for (std::string_view row : Rows(code)) {
    if (!absl::ConsumePrefix(&row, "uses | inc/lib/lib_fs.h | ")) continue;
    EXPECT_TRUE(absl::ConsumeSuffix(&row, " | use.cc")) << row;
    uses.emplace_back(row);
  }
  return uses;
}

class HeaderUsesNoneTest
    : public testing::TestWithParam<bedrock::NamedInput<std::string_view>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(HeaderUsesNoneTest, UsesNothingOfTheHeader) {
  EXPECT_THAT(Uses(GetParam().input), IsEmpty());
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, HeaderUsesNoneTest,
    testing::Values(
        bedrock::NamedInput<std::string_view>{
            "IncludingTheHeaderUsesNothingOfIt", "int f() { return 1; }"},
        bedrock::NamedInput<std::string_view>{
            "AMacroOfTheCompilerIsNotOfTheHeader", "int n = __LINE__;"}),
    bedrock::CaseName());

TEST(HeaderUsesTest, AStructureIsUsedByNameAndByMember) {
  EXPECT_THAT(Uses("lib_stat s;"), ElementsAre("struct | lib_stat | 1"));
  EXPECT_THAT(Uses("template <typename T> auto g(T t) { return t.gen; }\n"
                   "struct lib_stat s; unsigned h() { return g(s); }"),
              ElementsAre("struct | lib_stat | 1"));
  EXPECT_THAT(Uses("int f(lib_stat *s) { return s->nested.inner; }"),
              ElementsAre("struct | lib_stat | 1"));
}

TEST(HeaderUsesTest, AStructureInsideAnotherIsAUseOfBoth) {
  EXPECT_THAT(Uses("int f(lib_stat *s) { return s->when.seconds; }"),
              ElementsAre("struct | lib_stat | 1", "struct | lib_time | 1"));
}

TEST(HeaderUsesTest, ATypedefAndAnUnnamedStructureHaveTheirNames) {
  EXPECT_THAT(Uses("lib_time_t *t;"), ElementsAre("type | lib_time_t | 1"));
  EXPECT_THAT(Uses("lib_time_t t;"),
              ElementsAre("struct | lib_time | 1", "type | lib_time_t | 1"));
  EXPECT_THAT(
      Uses("int f(lib_unnamed_t *u) { return u->first; }"),
      ElementsAre("struct | lib_unnamed_t | 1", "type | lib_unnamed_t | 1"));
}

TEST(HeaderUsesTest, ANumberIsAUseAndSoIsWhatItsMacroNames) {
  EXPECT_THAT(Uses("int n = LIB_NUMBER;"),
              ElementsAre("macro | LIB_NUMBER | 1"));
  EXPECT_THAT(Uses("int n = LIB_MODE_ONE;"),
              ElementsAre("number | LIB_MODE_ONE | 1"));
  EXPECT_THAT(Uses("unsigned long n = LIB_CALL;"),
              ElementsAre("macro | LIB_CALL | 1", "macro | LIB_NUMBER | 1",
                          "struct | lib_request | 1"));
}

TEST(HeaderUsesTest, AMacroHasTheLinesOfItsDefinition) {
  EXPECT_THAT(Uses("int n = LIB_SHIFT(1);"),
              ElementsAre("macro | LIB_SHIFT | 2"));
}

// From the return type, on a line of its own, to the closing brace.
TEST(HeaderUsesTest, AnInlineFunctionHasTheLinesOfItsWholeDefinition) {
  EXPECT_THAT(Uses("int f(lib_stat *s) { return lib_gen(s); }"),
              Contains("function | lib_gen | 5"));
  EXPECT_THAT(Uses("auto *p = &lib_gen;"), Contains("function | lib_gen | 5"));
  EXPECT_THAT(Uses("namespace n { using ::lib_gen; }"),
              Contains("function | lib_gen | 5"));
  EXPECT_THAT(Uses("int f() { return lib_class().Get(); }"),
              Contains("function | Get | 1"));
}

TEST(HeaderUsesTest, AFunctionWithoutABodyHasNoLines) {
  EXPECT_THAT(Uses("int f() { return lib_linked(); }"),
              ElementsAre("function | lib_linked | 0"));
}

TEST(HeaderUsesTest, AVariableOfTheLibraryIsNoneOfTheKinds) {
  EXPECT_THAT(Uses("int f() { return lib_table; }"),
              ElementsAre("other | lib_table | 1"));
}

TEST(HeaderUsesTest, AFunctionThatIsUsedTwiceIsOneUse) {
  EXPECT_THAT(Uses("int f() { return lib_hidden() + lib_hidden(); }"),
              ElementsAre("function | lib_hidden | 1"));
}

TEST(HeaderUsesTest, AFunctionInAMacroIsSeen) {
  EXPECT_THAT(Uses("#define OURS(s) lib_gen(s)\n"
                   "int f(lib_stat *s) { return OURS(s); }"),
              Contains("function | lib_gen | 5"));
  EXPECT_THAT(
      Uses("int f() { return LIB_HIDDEN; }"),
      ElementsAre("function | lib_hidden | 1", "macro | LIB_HIDDEN | 1"));
}

TEST(HeaderUsesTest, WhatAUsedFunctionOfTheHeaderUsesIsUsedToo) {
  EXPECT_THAT(Uses("int f() { return lib_outer(); }"),
              ElementsAre("function | lib_hidden | 1",
                          "function | lib_outer | 1", "macro | LIB_SHIFT | 2"));
}

TEST(HeaderUsesTest, AHeaderWithoutTheNoticeIsNotRead) {
  EXPECT_THAT(RowsOf(HeaderUsesAction, "#include <own.h>\nlib_stat s;",
                     {{"inc/own.h", "struct lib_stat { int gen; };"}}),
              IsEmpty());
}

TEST(HeaderUsesTest, WhatTheHeaderDefinesIsListedAndItsGuardIsNot) {
  std::vector<std::string> defines;
  for (std::string_view row : Rows("")) {
    if (absl::ConsumePrefix(&row, "defines | inc/lib/lib_fs.h | ")) {
      defines.emplace_back(row);
    }
  }
  EXPECT_THAT(defines,
              ElementsAre("enum | (unnamed)", "enum | lib_mode",
                          "function | lib_gen", "function | lib_hidden",
                          "function | lib_linked", "function | lib_outer",
                          "macro | LIB_CALL", "macro | LIB_HIDDEN",
                          "macro | LIB_NUMBER", "macro | LIB_SHIFT",
                          "number | LIB_MODE_ONE", "number | LIB_UNNAMED",
                          "other | lib_table", "struct | lib_class",
                          "struct | lib_request", "struct | lib_stat",
                          "struct | lib_time", "struct | lib_unnamed_t",
                          "type | lib_time_t", "type | lib_unnamed_t"));
}

TEST(NoticedHeadersTest, AHeaderIsFoundByItsNoticeThroughAnother) {
  EXPECT_THAT(
      RowsOf(NoticedHeadersAction,
             "// SPDX-License-Identifier: LGPL-2.1\n#include <all.h>\n",
             {{"inc/all.h",
               "#include <lib.h>\n#include <gpl.h>\n"
               "#include <glibc.h>\n#ifdef NO\n"
               "#include <not.h>\n#endif\n"},
              {"inc/lib.h", "/* the GNU Lesser General Public License */"},
              {"inc/gpl.h", "// SPDX-License-Identifier: GPL-2.0\n"},
              {"inc/glibc.h",
               "/* This file is part of the GNU C Library.\n"
               "   Lesser General Public License */"},
              {"inc/not.h", "// SPDX-License-Identifier: GPL-2.0\n"}}),
      ElementsAre("includes | gpl | inc/gpl.h | use.cc",
                  "includes | lgpl | inc/lib.h | use.cc"));
}

// Runs WriteHeaderUses on real files.
class WriteHeaderUsesTest : public ::testing::Test {
 protected:
  WriteHeaderUsesTest() {
    EXPECT_THAT(WriteStringToFile(Path("lib.h"), kHeader), IsOk());
  }

  static std::string Path(std::string_view name) {
    return absl::StrCat(::testing::TempDir(), "/", name);
  }

  static absl::Status Write(std::string_view code) {
    std::string source = Path("use.cc");
    if (absl::Status written = WriteStringToFile(source, code); !written.ok()) {
      return written;
    }
    return WriteHeaderUses(
        std::vector<std::string>{Path("rows"), "/no/clang", source, "-I",
                                 ::testing::TempDir(), "-DFLAG=LIB_NUMBER"});
  }

  static absl::StatusOr<std::string> Written() {
    return ReadFileToString(Path("rows"));
  }
};

TEST_F(WriteHeaderUsesTest, TheUsesAreReadWithTheFlagsAndWritten) {
  EXPECT_THAT(Write("#include <lib.h>\nint i = FLAG;\n"), IsOk());
  EXPECT_THAT(
      Written(),
      IsOkAndHolds(AllOf(
          StartsWith("defines | "), HasSubstr("\nincludes | lgpl | "),
          HasSubstr(" | macro | LIB_NUMBER | 1 | "), EndsWith("/use.cc\n"))));
}

TEST_F(WriteHeaderUsesTest, ASourceWithoutSuchAHeaderHasNoRows) {
  EXPECT_THAT(Write("int i;\n"), IsOk());
  EXPECT_THAT(Written(), IsOkAndHolds(""));
}

TEST_F(WriteHeaderUsesTest, ASourceThatCannotBeReadIsAnError) {
  EXPECT_THAT(Write("#include <none.h>\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(
      Write("#include <lib.h>\nint i = none;\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("cannot read")));
}

TEST_F(WriteHeaderUsesTest, TooFewArgumentsGiveTheUsage) {
  EXPECT_THAT(WriteHeaderUses(std::vector<std::string>{"rows", "clang"}),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("usage")));
}

// The program (header_uses_main.cc), as the build runs it.
TEST_F(WriteHeaderUsesTest, TheProgramWritesTheRowsOrSaysWhatFailed) {
  std::string program = RequiredVariable("HEADER_USES");
  std::string source = Path("use.cc");
  ASSERT_THAT(WriteStringToFile(source, "#include <lib.h>\n"), IsOk());
  std::vector<std::string> argv = {"header_uses", Path("program_rows"),
                                   "/no/clang",   source,
                                   "-I",          ::testing::TempDir()};
  ASSERT_OK_AND_ASSIGN(ProgramRun run,
                       RunProgram(program, argv, Capture::kOutput));
  EXPECT_EQ(run.wait_status, 0) << run.output;
  EXPECT_THAT(ReadFileToString(Path("program_rows")),
              IsOkAndHolds(HasSubstr("includes | lgpl | ")));

  argv.resize(2);
  ASSERT_OK_AND_ASSIGN(run, RunProgram(program, argv, Capture::kOutput));
  EXPECT_NE(run.wait_status, 0);
  EXPECT_THAT(run.output, HasSubstr("usage: header_uses OUTPUT "));
}

}  // namespace
}  // namespace dcfs
