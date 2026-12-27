// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The mutants of $FIXTURE, whose AST the pinned clang ($CLANG_FILES has it)
// prints with the options that the tester uses.
#include "tools/mutation/cpp_mutants.h"

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/mutation/cpp_arid.h"
#include "tools/mutation/cpp_ast.h"
#include "tools/mutation/cpp_operators.h"
#include "tools/mutation/mutant.h"
#include "tools/mutation/test_ast.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::Contains;
using ::testing::Each;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Pair;
using ::testing::SizeIs;

constexpr CppOperator kDropBranchOnly[] = {CppOperator::kDropBranch};

// Runs the pinned clang on `source` with the arguments.
absl::StatusOr<ScriptOutcome> RunClang(std::vector<std::string> arguments,
                                       ScriptCapture capture) {
  std::vector<std::string> files =
      absl::StrSplit(ScriptEnv("CLANG_FILES"), ' ');
  auto clang = absl::c_find_if(files, [](std::string_view file) {
    return file.ends_with("/bin/clang");
  });
  if (clang == files.end()) {
    return NotFoundErrorBuilder() << "no bin/clang in $CLANG_FILES";
  }
  arguments.insert(arguments.begin(),
                   {"--no-default-config", "-nostdinc", "-std=c++20"});
  return RunScript(*clang, arguments, {.capture = capture});
}

struct ParsedSource {
  std::string path;
  std::string source;
  AstDump dump;
};

absl::StatusOr<ParsedSource> ParseSource(std::string path) {
  ASSIGN_OR_RETURN(std::string source, ScriptReadFile(path));
  ASSIGN_OR_RETURN(
      ScriptOutcome printed,
      RunClang(AstDumpArguments(path, "dcfs::"), ScriptCapture::kStdout));
  if (printed.exit_code != 0) {
    return InternalErrorBuilder() << "clang exited with " << printed.exit_code;
  }
  ASSIGN_OR_RETURN(AstDump dump, AstDump::Parse(printed.output, path));
  return ParsedSource{.path = std::move(path),
                      .source = std::move(source),
                      .dump = std::move(dump)};
}

// "OP: BEFORE => AFTER" of each.
std::vector<std::string> Shown(const std::vector<Mutant> &mutants) {
  std::vector<std::string> shown;
  shown.reserve(mutants.size());
  for (const Mutant &mutant : mutants) {
    shown.push_back(absl::StrCat(mutant.op, ": ", mutant.before, " => ",
                                 mutant.replacement));
  }
  return shown;
}

class FixtureTest : public ::testing::Test {
 protected:
  static void SetUpTestSuite() {
    Fixture() = ParseSource(ScriptEnv("FIXTURE"));
  }

  void SetUp() override {
    ASSERT_THAT(Fixture(), ::absl_testing::IsOk());
    ASSERT_OK_AND_ASSIGN(std::string arid,
                         ScriptReadFile(ScriptPathFromEnv("ARID")));
    ASSERT_OK_AND_ASSIGN(arid_, CppAridRules::Parse(arid));
  }

  // What clang makes of the fixture, for all the tests.
  static absl::StatusOr<ParsedSource> &Fixture() {
    static absl::NoDestructor<absl::StatusOr<ParsedSource>> parsed(
        absl::UnknownError("not read"));
    return *parsed;
  }

  // The mutants of the function `name`, arid or not.
  std::vector<std::string> Of(
      std::string_view name,
      std::span<const CppOperator> operators = kDefaultCppOperators) {
    return Shown(Mutants(name, CppAridRules(), operators));
  }

  std::vector<std::string> NotAridOf(std::string_view name) {
    return Shown(Mutants(name, arid_, kDefaultCppOperators));
  }

  std::vector<Mutant> Mutants(std::string_view name, const CppAridRules &arid,
                              std::span<const CppOperator> operators) {
    CppFunctionRules rules = {.names = {std::string(name)}};
    return CppMutants(Fixture()->dump,
                      {.file = "f.cc",
                       .source = Fixture()->source,
                       .rules = rules,
                       .arid = arid,
                       .operators = operators},
                      skipped_);
  }

  CppAridRules arid_;
  SkippedCounts skipped_;
};

// The mutants of a dump that is made here.
std::vector<std::string> MutantsOfDump(
    std::string_view source, const std::vector<std::string> &functions,
    const CppFunctionRules &rules,
    std::optional<std::span<const LineRange>> changed = std::nullopt) {
  auto dump = AstDump::Parse(absl::StrJoin(functions, ""), "a.cc");
  if (!dump.ok()) {
    ADD_FAILURE() << dump.status();
    return {};
  }
  SkippedCounts skipped;
  return Shown(CppMutants(*dump,
                          {.file = "a.cc",
                           .source = source,
                           .rules = rules,
                           .arid = CppAridRules(),
                           .changed = changed},
                          skipped));
}

// The function `name` of the text, which calls End().
std::string CallsEnd(std::string_view source, std::string_view name,
                     std::string_view text) {
  std::string call = NodeJson(source, {.kind = "CallExpr",
                                       .text = "End()",
                                       .inner = {ReferenceJson(source, "End")},
                                       .members = {TypeMember("void")}});
  return FunctionJson(source, {.name = name, .text = text, .body = {call}});
}

TEST(CppMutantsTest, AMutantIsInItsFunctionAndIsThereOnce) {
  constexpr std::string_view kSource = "aa { End(); } bb";
  std::string whole = CallsEnd(kSource, "f", "aa { End(); }");
  EXPECT_THAT(MutantsOfDump(kSource, {whole, whole}, {.all = true}), SizeIs(1));
  EXPECT_THAT(MutantsOfDump(kSource,
                            {CallsEnd(kSource, "after", "bb"),
                             CallsEnd(kSource, "before", "aa {")},
                            {.all = true}),
              IsEmpty());
}

TEST(CppMutantsTest, AFunctionWithoutAPlaceIsNotChanged) {
  constexpr std::string_view kSource = "aa { End(); }";
  std::vector<std::string> unspelled = {CallsEnd(kSource, "f", "")};
  std::vector<LineRange> all = {{.first = 1, .last = 2}};
  EXPECT_THAT(MutantsOfDump(kSource, unspelled, {.all = true}), SizeIs(1));
  EXPECT_THAT(MutantsOfDump(kSource, unspelled, {.all = true}, all), IsEmpty());
}

TEST(CppMutantsTest, ACallWithoutANameIsNotSelected) {
  ASSERT_OK_AND_ASSIGN(std::vector<CppScopeFile> scope,
                       ParseCppScope("file a.cc //a\ncalls .*\n"));
  std::string call = NodeJson("End()", {.kind = "CallExpr", .text = "End()"});
  EXPECT_THAT(MutantsOfDump("End()", {FunctionJson("End()", {.body = {call}})},
                            scope[0].rules),
              IsEmpty());
}

TEST_F(FixtureTest, OperatorsAreReplaced) {
  EXPECT_THAT(Of("Relational"), ElementsAre("relational <: < => <="));
  EXPECT_THAT(Of("Logical"), ElementsAre("logical &&: && => ||"));
}

TEST_F(FixtureTest, ConditionsAreNegated) {
  EXPECT_THAT(
      Of("Negations", std::vector<CppOperator>{CppOperator::kNegate}),
      ElementsAre("negate-if: a => !(a)", "negate-while: a => !(a)",
                  "negate-for: i < 3 => !(i < 3)", "negate-?:: a => !(a)"));
}

TEST_F(FixtureTest, AnEnumeratorBecomesItsOpposite) {
  EXPECT_THAT(Of("Swaps"), ElementsAre("swap kFound/kNegative: Kind::kFound "
                                       "=> Kind::kNegative"));
}

TEST_F(FixtureTest, LiteralsOfASumOrAComparisonAreNudged) {
  EXPECT_THAT(Of("Constants"), ElementsAre("nudge 8: 7 => 8", "nudge 6: 7 => 6",
                                           "nudge 0: 7 => 0"));
  EXPECT_THAT(
      Of("Negations", std::vector<CppOperator>{CppOperator::kConstant}),
      ElementsAre("nudge 4: 3 => 4", "nudge 2: 3 => 2", "nudge 0: 3 => 0"));
  EXPECT_THAT(Of("ConstantsOutsideArithmetic"), IsEmpty());
  // For 1, one less and 0 are the same.
  EXPECT_THAT(Of("Other"), ElementsAre("nudge 4: 3 => 4", "nudge 2: 3 => 2",
                                       "nudge 0: 3 => 0", "nudge 2: 1 => 2",
                                       "nudge 0: 1 => 0"));
}

TEST_F(FixtureTest, StatementsAreDeleted) {
  EXPECT_THAT(Of("Statements"),
              ElementsAre("delete-call End: m.End() => (void)0",
                          "delete-statement: a = 5 => (void)0",
                          "delete-statement: ++a => (void)0",
                          "delete-call Touch: Touch(a) => (void)0",
                          "delete-call Mark: (void)m.Mark(a) => (void)0"));
  EXPECT_THAT(Of("Unbraced"),
              ElementsAre("negate-if: a => !(a)",
                          "delete-call End: m.End() => (void)0"));
}

TEST_F(FixtureTest, APhaseWhoseStatusIsUsedSucceeds) {
  EXPECT_THAT(
      Of("Marks"),
      ElementsAre("delete-call Mark: m.Mark(1) => absl::OkStatus()",
                  "delete-call BeginThing: BeginThing() => absl::OkStatus()",
                  "error->ok: status => absl::OkStatus()"));
}

TEST_F(FixtureTest, ReturnedStatusesAreReplaced) {
  EXPECT_THAT(Of("ErrorOut"),
              ElementsAre("error->ok: absl::InternalError(\"boom\") => "
                          "absl::OkStatus()"));
  EXPECT_THAT(Of("OkOut"), ElementsAre("ok->error: absl::OkStatus() => "
                                       "absl::InternalError(\"mutant\")"));
  EXPECT_THAT(
      Of("ValueOut"),
      ElementsAre("value->error: a => absl::InternalError(\"mutant\")"));
  EXPECT_THAT(Of("StatusOut"), IsEmpty());
  // The return of a lambda is not that of the function around it.
  EXPECT_THAT(Of("Inner"), IsEmpty());
}

TEST_F(FixtureTest, ArgumentsOfOneTypeAreSwapped) {
  EXPECT_THAT(
      Of("Swapping", std::vector<CppOperator>{CppOperator::kSwapArguments}),
      ElementsAre("swap-args: x, y => y, x"));
}

TEST_F(FixtureTest, TheBodyOfAMacroOfAHeaderHasNoMutants) {
  EXPECT_THAT(
      Of("FromMacro"),
      ElementsAre("delete-call BeginThing: BeginThing() => absl::OkStatus()",
                  "ok->error: absl::OkStatus() => "
                  "absl::InternalError(\"mutant\")"));
  EXPECT_THAT(Of("FromMacro", kDropBranchOnly), IsEmpty());
}

TEST_F(FixtureTest, ADroppedConditionIsStillEvaluated) {
  EXPECT_THAT(
      Of("Branches", kDropBranchOnly),
      ElementsAre(
          "drop-branch never if: a < b => (a < b) && false",
          "drop-branch always if: a < b => (a < b) || true",
          "drop-branch never if: NextOf(a) > 2 => (NextOf(a) > 2) && false",
          "drop-branch always if: NextOf(a) > 2 => (NextOf(a) > 2) || true"));
  EXPECT_THAT(
      Of("Conditional", kDropBranchOnly),
      ElementsAre("drop-branch never ?:: NextOf(a) => (NextOf(a)) && false",
                  "drop-branch always ?:: NextOf(a) => (NextOf(a)) || true"));
  EXPECT_THAT(
      Of("InitializedIf", kDropBranchOnly),
      ElementsAre("drop-branch never if: next > 2 => (next > 2) && false",
                  "drop-branch always if: next > 2 => (next > 2) || true"));
  EXPECT_THAT(
      Of("DeclaredIf", kDropBranchOnly),
      ElementsAre("drop-branch never if: int next = NextOf(a) => "
                  "int next = NextOf(a); (next) && false",
                  "drop-branch always if: int next = NextOf(a) => "
                  "int next = NextOf(a); (next) || true",
                  "drop-branch never if: Handle handle = OpenHandle(a) => "
                  "Handle handle = OpenHandle(a); (handle) && false",
                  "drop-branch always if: Handle handle = OpenHandle(a) => "
                  "Handle handle = OpenHandle(a); (handle) || true"));
  EXPECT_THAT(Of("NoLoopBranch", kDropBranchOnly), IsEmpty());
  EXPECT_THAT(skipped_, IsEmpty());
}

TEST_F(FixtureTest, AConditionThatCannotBeDroppedIsCounted) {
  EXPECT_THAT(Of("NoForm", kDropBranchOnly), IsEmpty());
  EXPECT_THAT(
      skipped_,
      ElementsAre(Pair("drop-branch: a constant condition", 1),
                  Pair("drop-branch: a declaration and an initializer", 1),
                  Pair("drop-branch: if constexpr or consteval", 1)));
}

TEST_F(FixtureTest, AridPartsHaveNoMutants) {
  EXPECT_THAT(Of("Logging"), Contains("relational !=: != => =="));
  EXPECT_THAT(NotAridOf("Logging"), ElementsAre("relational ==: == => !="));
  EXPECT_THAT(NotAridOf("LoggingMultiline"),
              ElementsAre("delete-statement: a = a + 1 => (void)0",
                          "nudge 2: 1 => 2", "nudge 0: 1 => 0"));
  for (std::string_view name : {"ToString", "DebugString", "AbslStringify"}) {
    EXPECT_THAT(Of(name), Not(IsEmpty())) << name;
    EXPECT_THAT(NotAridOf(name), IsEmpty()) << name;
  }
  // The message of an error is text, and its return is code.
  EXPECT_THAT(Of("Messages"), Contains(HasSubstr("relational <")));
  EXPECT_THAT(NotAridOf("Messages"), ElementsAre(HasSubstr("error->ok")));
  EXPECT_THAT(skipped_, Contains(Pair(HasSubstr("arid span: The message"), 4)));
}

TEST_F(FixtureTest, AMutantHasOneNameHoweverItIsAskedFor) {
  CppFunctionRules all = {.all = true};
  CppAridRules none;
  CppMutationInput input = {
      .file = "f.cc", .source = Fixture()->source, .rules = all, .arid = none};
  std::vector<Mutant> whole = CppMutants(Fixture()->dump, input, skipped_);
  for (const Mutant &mutant : whole) {
    EXPECT_EQ(Fixture()->source.substr(mutant.start, mutant.end - mutant.start),
              mutant.before);
    EXPECT_EQ(mutant.key, MutantKey(mutant));
  }
  // Statements and Unbraced both delete `m.End()`, but Mark(1) only is in
  // Marks: a change of one function gives its mutants alone.
  auto marks = absl::c_find_if(
      whole, [](const Mutant &mutant) { return mutant.function == "Marks"; });
  ASSERT_NE(marks, whole.end());
  std::vector<LineRange> changed = {
      {.first = marks->line, .last = marks->line}};
  input.changed = changed;
  std::vector<Mutant> part = CppMutants(Fixture()->dump, input, skipped_);
  EXPECT_THAT(part, SizeIs(3));
  EXPECT_THAT(part, Each(Field(&Mutant::function, "Marks")));
}

TEST_F(FixtureTest, AFunctionIsSelectedByWhatItCalls) {
  ASSERT_OK_AND_ASSIGN(
      std::vector<CppScopeFile> scope,
      ParseCppScope("file f.cc //f:f  # a file\n  calls ^(Begin|End)\n"));
  ASSERT_THAT(scope, SizeIs(1));
  EXPECT_EQ(scope[0].file, "f.cc");
  EXPECT_EQ(scope[0].target, "//f:f");
  std::vector<std::string> functions;
  for (const Mutant &mutant : CppMutants(Fixture()->dump,
                                         {.file = "f.cc",
                                          .source = Fixture()->source,
                                          .rules = scope[0].rules,
                                          .arid = arid_},
                                         skipped_)) {
    if (functions.empty() || functions.back() != mutant.function) {
      functions.push_back(mutant.function);
    }
  }
  EXPECT_THAT(functions,
              ElementsAre("Statements", "Unbraced", "Marks", "FromMacro"));
}

TEST(CppScopeTest, ABadLineIsAnError) {
  for (std::string_view bad :
       {"all\n", "file f.cc\n", "file f.cc //f:f\nnames\n",
        "file f.cc //f:f\nall f\n", "file f.cc //f:f\ncalls a b\n",
        "file f.cc //f:f\ncalls (\n", "file f.cc //f:f\nsome F\n"}) {
    EXPECT_THAT(ParseCppScope(bad), StatusIs(absl::StatusCode::kInvalidArgument,
                                             HasSubstr("scope.txt:")))
        << bad;
  }
}

TEST(CppAstTest, AnUnreadableDumpIsAnError) {
  EXPECT_THAT(AstDump::Parse("{\n  \"kind\": \n}\n", "f.cc"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(CppOperatorTest, EachIsFoundByItsName) {
  for (CppOperator which : kDefaultCppOperators) {
    EXPECT_EQ(CppOperatorNamed(CppOperatorName(which)), which);
  }
  EXPECT_EQ(CppOperatorNamed("drop-branch"), CppOperator::kDropBranch);
  EXPECT_EQ(CppOperatorNamed("no-such-operator"), std::nullopt);
}

// A source that builds clean with every warning, which the fixture does not.
// The `#` stands apart, else //tools:approved_macros_test reads our macro.
class DropBranchBuildTest : public ::testing::Test {
 protected:
  static constexpr std::string_view kSource =
      "#"
      R"src(define PICK(x) (x)
namespace dcfs {
struct Handle { explicit operator bool() const; };
Handle OpenHandle(int a);
int NextOf(int a);
int Spread(int a);
int Spread(int a) {
  if (a < 2) {
    a = NextOf(a);
  }
  if (NextOf(a) > 2) {
    return 1;
  } else {
    return 2;
  }
}
int Early(int a);
int Early(int a) {
  if (int next = NextOf(a); next > 2) {
    return next;
  }
  if (int next = NextOf(a)) {
    return next;
  }
  if (Handle handle = OpenHandle(a)) {
    return 2;
  } else {
    return 3;
  }
}
int Cond(int a);
int Cond(int a) { return NextOf(a) ? 3 : 4; }
int Counted(int a);
int Counted(int a) {
  for (int i = 0; i < a; ++i) {
    if (NextOf(i) > 2) {
      return i;
    }
  }
  return 0;
}
int Wrapped(int a);
int Wrapped(int a) { return PICK(NextOf(a) ? 5 : 6); }
}  // namespace dcfs
)src";

  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(directory_, ScriptNewDirectory("snippet"));
    ASSERT_THAT(Compile(kSource), ::absl_testing::IsOk());
    ASSERT_OK_AND_ASSIGN(ParsedSource parsed, ParseSource(Path()));
    CppFunctionRules all = {.all = true};
    CppAridRules none;
    SkippedCounts skipped;
    mutants_ = CppMutants(parsed.dump,
                          {.file = "snippet.cc",
                           .source = kSource,
                           .rules = all,
                           .arid = none,
                           .operators = kDropBranchOnly},
                          skipped);
  }

  std::string Path() const { return absl::StrCat(directory_, "/snippet.cc"); }

  // The error has what the compiler says.
  absl::Status Compile(std::string_view source) const {
    RETURN_IF_ERROR(ScriptWriteFile(Path(), source));
    ASSIGN_OR_RETURN(
        ScriptOutcome outcome,
        RunClang(
            {"-fsyntax-only", "-Weverything", "-Werror", "-Wno-c++98-compat",
             "-Wno-c++98-compat-pedantic", "-Wno-padded", Path()},
            ScriptCapture::kOutput));
    if (outcome.exit_code == 0) return absl::OkStatus();
    return InvalidArgumentErrorBuilder() << outcome.output;
  }

  std::string directory_;
  std::vector<Mutant> mutants_;
};

TEST_F(DropBranchBuildTest, EveryMutantBuildsWithEveryWarning) {
  EXPECT_THAT(mutants_, SizeIs(16));
  for (const Mutant &mutant : mutants_) {
    ASSERT_OK_AND_ASSIGN(std::string mutated,
                         WithMutants(kSource, std::span(&mutant, 1)));
    EXPECT_THAT(Compile(mutated), ::absl_testing::IsOk()) << mutant.key;
  }
}

TEST_F(DropBranchBuildTest, WithoutThePragmaDeadCodeDoesNotBuild) {
  ASSERT_THAT(mutants_, Not(IsEmpty()));
  Mutant bare = mutants_[0];
  bare.operator_name = "another";
  ASSERT_OK_AND_ASSIGN(std::string mutated,
                       WithMutants(kSource, std::span(&bare, 1)));
  EXPECT_THAT(Compile(mutated), StatusIs(absl::StatusCode::kInvalidArgument,
                                         HasSubstr("unreachable-code")));
}

}  // namespace
}  // namespace dcfs
