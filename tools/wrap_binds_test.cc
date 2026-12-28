// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks of tools/wrap_binds.h over fixture manifests and nm output. The
// refusals' texts are pinned whole, and each cites a file of the tree (the
// test's data; groundrules/refusal_testonly.h).
#include "tools/wrap_binds.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "bedrock/testonly/case_name.h"
#include "gmock/gmock.h"
#include "groundrules/refusal.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using Problems = std::vector<Refusal>;
std::vector<std::string> Texts(const Problems &problems) {
  return TextsOfRealRules(problems);
}

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

// A binary whose wrappers do not count (the counters have tests of their
// own below: Counting).
WrapTarget Wrapping(std::vector<std::string> linkopts) {
  return {.label = "//dcfs:t_bin",
          .path = "dcfs/t_bin",
          .linkopts = std::move(linkopts),
          .uncounted = "fixture"};
}

// A binary whose wrappers each count their firing.
WrapTarget Counting(std::vector<std::string> linkopts) {
  WrapTarget target = Wrapping(std::move(linkopts));
  target.uncounted = "";
  target.generator = "wrapped_qemu_cc_test";
  return target;
}

constexpr char kNm[] =
    "read T 401000 20\n"
    "__wrap_read T 402000 10\n"
    "write U\n"
    "weak_thing w\n"
    "weak_object v\n"
    "binary.a: not-a-type-letter\n"
    "\n";

TEST(ReadNmSymbols, SplitsDefinedFromUndefined) {
  NmSymbols symbols = ReadNmSymbols(kNm);
  EXPECT_TRUE(symbols.defined.contains("read"));
  EXPECT_TRUE(symbols.defined.contains("__wrap_read"));
  EXPECT_TRUE(symbols.undefined.contains("write"));
  EXPECT_TRUE(symbols.undefined.contains("weak_thing"));
  EXPECT_TRUE(symbols.undefined.contains("weak_object"));
  EXPECT_FALSE(symbols.defined.contains("write"));
  EXPECT_FALSE(symbols.defined.contains("binary.a:"));
}

TEST(ReadNmSymbols, ImportsLoseTheirVersion) {
  NmSymbols symbols = ReadNmSymbols("read@GLIBC_2.2.5 U\n");
  EXPECT_TRUE(symbols.undefined.contains("read"));
  EXPECT_FALSE(symbols.undefined.contains("read@GLIBC_2.2.5"));
}

struct CleanBinary {
  std::string_view name;
  std::string option;
  std::string_view symbols;
};

class CheckWrapBinaryCleanTest : public testing::TestWithParam<CleanBinary> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(CheckWrapBinaryCleanTest, HasNoProblem) {
  EXPECT_THAT(CheckWrapBinary(Wrapping({GetParam().option}),
                              ReadNmSymbols(GetParam().symbols)),
              IsEmpty());
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, CheckWrapBinaryCleanTest,
    testing::Values(CleanBinary{"BothDefinedIsClean", "-Wl,--wrap=read", kNm},
                    CleanBinary{"RealImportedByADynamicLinkIsClean",
                                "-Wl,--wrap=write",
                                "__wrap_write T 1 1\nwrite U\n"},
                    CleanBinary{"LibmsOwnScalbnWrappersAreNotAsked",
                                "-Wl,--wrap=read",
                                "read T 1 1\n__wrap_read T 2 1\n"
                                "__wrap_scalbn T 3 1\n"
                                "__wrap_scalbnf T 4 1\n"
                                "__wrap_scalbnl T 5 1\n"}),
    bedrock::CaseName());

TEST(CheckWrapBinary, RealMissingNamesTheWrap) {
  std::vector<std::string> problems = Texts(CheckWrapBinary(
      Wrapping({"-Wl,--wrap=_ZN3foo3barEv"}),
      ReadNmSymbols("__wrap__ZN3foo3barEv T 1 1\n_ZN3foo3barEi T 2 1\n")));
  ASSERT_EQ(problems.size(), 1);
  EXPECT_EQ(problems[0],
            "target //dcfs:t_bin: --wrap=_ZN3foo3barEv names a symbol that is "
            "not in the binary: the name is misspelt or stale, and nothing is "
            "wrapped; fix: name the function the code calls in its --wrap "
            "linkopt, or drop the linkopt; see tools/wrap_binds.h");
}

TEST(CheckWrapBinary, WrapperMissingNamesTheWrapper) {
  std::vector<std::string> problems = Texts(CheckWrapBinary(
      Wrapping({"-Wl,--wrap=read"}), ReadNmSymbols("read T 1 1\n")));
  ASSERT_EQ(problems.size(), 1);
  EXPECT_EQ(problems[0],
            "target //dcfs:t_bin: --wrap=read has no defined __wrap_read in "
            "the binary: the wrapper is missing or named otherwise; fix: "
            "define __wrap_read in a source the binary links, or correct the "
            "name in its --wrap linkopt; see tools/wrap_binds.h");
}

TEST(CheckWrapBinary, StaleNameOnBothSidesIsStillCaught) {
  // The rename case: the flag and the wrapper agree on a name that no longer
  // exists, and the wrapper never calls the real function.
  std::vector<std::string> problems =
      Texts(CheckWrapBinary(Wrapping({"-Wl,--wrap=old"}),
                            ReadNmSymbols("__wrap_old T 1 1\nnew T 2 1\n")));
  ASSERT_EQ(problems.size(), 1);
  EXPECT_EQ(problems[0],
            "target //dcfs:t_bin: --wrap=old names a symbol that is not in "
            "the binary: the name is misspelt or stale, and nothing is "
            "wrapped; fix: name the function the code calls in its --wrap "
            "linkopt, or drop the linkopt; see tools/wrap_binds.h");
}

TEST(CheckWrapBinary, WrapperWithNoFlagIsAProblem) {
  std::vector<std::string> problems = Texts(CheckWrapBinary(
      Wrapping({"-Wl,--wrap=read"}),
      ReadNmSymbols("read T 1 1\n__wrap_read T 2 1\n__wrap_stat T 3 1\n")));
  ASSERT_EQ(problems.size(), 1);
  EXPECT_EQ(problems[0],
            "target //dcfs:t_bin: defines __wrap_stat but has no "
            "-Wl,--wrap=stat: that function runs unwrapped; fix: add "
            "-Wl,--wrap=stat to the binary's linkopts, or delete the "
            "function; see tools/wrap_binds.h");
}

TEST(CheckWrapBinary, ALookalikeOfLibmsWrapperIsStillAsked) {
  std::vector<std::string> problems = Texts(CheckWrapBinary(
      Wrapping({"-Wl,--wrap=read"}),
      ReadNmSymbols("read T 1 1\n__wrap_read T 2 1\n__wrap_scalbnx T 3 1\n")));
  ASSERT_EQ(problems.size(), 1);
  EXPECT_THAT(problems[0], HasSubstr("has no -Wl,--wrap=scalbnx"));
}

TEST(CheckWrapBinary, AUndefinedWrapperDoesNotCount) {
  std::vector<std::string> problems =
      Texts(CheckWrapBinary(Wrapping({"-Wl,--wrap=read"}),
                            ReadNmSymbols("read T 1 1\n__wrap_read U\n")));
  ASSERT_EQ(problems.size(), 1);
  EXPECT_THAT(problems[0], HasSubstr("no defined __wrap_read"));
}

TEST(CheckWrapBinary, ACountedWrapperHasItsCounter) {
  EXPECT_THAT(
      CheckWrapBinary(Counting({"-Wl,--wrap=read"}),
                      ReadNmSymbols("read T 1 1\n__wrap_read T 2 1\n"
                                    "__dcfs_wrapper_calls_read d 3 1\n"
                                    "__dcfs_check_declared_suite A 0\n")),
      IsEmpty());
}

TEST(CheckWrapBinary, ATargetThatDeclaredNothingIsNamed) {
  std::vector<std::string> problems = Texts(
      CheckWrapBinary(Counting({"-Wl,--wrap=read"}),
                      ReadNmSymbols("read T 1 1\n__wrap_read T 2 1\n"
                                    "__dcfs_wrapper_calls_read d 3 1\n")));
  ASSERT_EQ(problems.size(), 1);
  EXPECT_EQ(problems[0],
            "target //dcfs:t_bin: has wraps and no "
            "__dcfs_check_declared_<mode>: its target does not say what its "
            "wrappers' check covers (wrapped_cc_test, wrapped_qemu_cc_test, "
            "test/qemu/wrapper_calls.bzl), so the check may be off for "
            "it; fix: make the target with wrapped_cc_test (a native test) or "
            "wrapped_qemu_cc_test (a guest's) and wrappers = \"suite\", "
            "\"scenario\" or \"off\"; see test/qemu/wrapper_calls.bzl");
}

TEST(CheckWrapBinary, ASymbolFromAPlainTargetDoesNotDeclare) {
  // A hand-written --defsym on a plain qemu_cc_test: its guest gets no
  // --dcfs_wrappers, so nothing is checked.
  WrapTarget target = Counting({"-Wl,--wrap=read"});
  target.generator = "qemu_cc_test";
  std::vector<std::string> problems = Texts(CheckWrapBinary(
      target, ReadNmSymbols("read T 1 1\n__wrap_read T 2 1\n"
                            "__dcfs_wrapper_calls_read d 3 1\n"
                            "__dcfs_check_declared_suite A 0\n")));
  ASSERT_EQ(problems.size(), 1);
  EXPECT_EQ(problems[0],
            "target //dcfs:t_bin: was made by \"qemu_cc_test\", not "
            "wrapped_cc_test or wrapped_qemu_cc_test: its run gets no "
            "--dcfs_wrappers, so nothing is checked whatever symbols the "
            "binary has; fix: make it with wrapped_cc_test (a native test) or "
            "wrapped_qemu_cc_test (a guest's) "
            "(test/qemu/wrapper_calls.bzl) instead; see "
            "tools/wrap_binds.h");
}

TEST(CheckWrapBinary, ANativeTargetMadeByTheNativeMacroDeclares) {
  WrapTarget target = Counting({"-Wl,--wrap=read"});
  target.generator = "wrapped_cc_test";
  EXPECT_THAT(CheckWrapBinary(
                  target, ReadNmSymbols("read T 1 1\n__wrap_read T 2 1\n"
                                        "__dcfs_wrapper_calls_read d 3 1\n"
                                        "__dcfs_check_declared_suite A 0\n")),
              IsEmpty());
}

TEST(CheckWrapBinary, ABinaryWithNoWrapsNeedsNoDeclaration) {
  WrapTarget target = Counting({});
  target.generator = "qemu_cc_test";
  EXPECT_THAT(CheckWrapBinary(target, ReadNmSymbols("read T 1 1\n")),
              IsEmpty());
}

TEST(CheckWrapBinary, AWrapperWithNoCounterIsNamed) {
  std::vector<std::string> problems = Texts(
      CheckWrapBinary(Counting({"-Wl,--wrap=read"}),
                      ReadNmSymbols("read T 1 1\n__wrap_read T 2 1\n"
                                    "__dcfs_check_declared_suite A 0\n")));
  ASSERT_EQ(problems.size(), 1);
  EXPECT_EQ(
      problems[0],
      "target //dcfs:t_bin: --wrap=read has no "
      "__dcfs_wrapper_calls_read: its wrapper does not say when it "
      "fired (a WrapperCalls, bedrock/testonly/wrapper_calls.h), so a test "
      "that never reaches it passes; fix: add a WrapperCalls named "
      "__dcfs_wrapper_calls_read in the wrapper's source and call "
      "Fired() where it does its work; see "
      "bedrock/testonly/wrapper_calls.h");
}

TEST(CheckWrapBinary, ACounterOfAnotherSymbolDoesNotCount) {
  // The wrapper counts under a stale name: the wrapped one has none.
  std::vector<std::string> problems = Texts(
      CheckWrapBinary(Counting({"-Wl,--wrap=pwrite"}),
                      ReadNmSymbols("pwrite T 1 1\n__wrap_pwrite T 2 1\n"
                                    "__dcfs_wrapper_calls_write d 3 1\n"
                                    "__dcfs_check_declared_suite A 0\n")));
  ASSERT_EQ(problems.size(), 1);
  EXPECT_THAT(problems[0], HasSubstr("__dcfs_wrapper_calls_pwrite"));
}

TEST(WrappedNames, AcceptsTheFourSpellings) {
  Problems problems;
  EXPECT_THAT(WrappedNames(Wrapping({"-Wl,--wrap=a", "-Wl,--wrap,b",
                                     "-Wl,-wrap=c", "-Wl,-wrap,d"}),
                           problems),
              ElementsAre("a", "b", "c", "d"));
  EXPECT_THAT(problems, IsEmpty());
}

TEST(WrappedNames, AFormItCannotSeeIsAProblem) {
  Problems problems;
  EXPECT_THAT(
      WrappedNames(Wrapping({"--wrap=a", "-Wl,--wrap=", "-Wl,--wrap=a,b"}),
                   problems),
      IsEmpty());
  std::vector<std::string> texts = Texts(problems);
  ASSERT_EQ(texts.size(), 3);
  EXPECT_EQ(texts[0],
            "target //dcfs:t_bin: linkopt --wrap=a mentions wrap but is not "
            "-Wl,--wrap=NAME, a form this check cannot see; fix: write it as "
            "-Wl,--wrap=NAME, one name per linkopt; see tools/wrap_binds.h");
}

TEST(ParseWrapManifest, ReadsBinariesAndTheirLinkopts) {
  Problems problems;
  std::vector<WrapTarget> targets = ParseWrapManifest(
      "binary\t//a:x\ta/x\nlinkopt\t//a:x\t-Wl,--wrap=f\n"
      "binary\t//a:y\ta/y\n",
      problems);
  EXPECT_THAT(problems, IsEmpty());
  ASSERT_EQ(targets.size(), 2);
  EXPECT_EQ(targets[0].path, "a/x");
  EXPECT_THAT(targets[0].linkopts, ElementsAre("-Wl,--wrap=f"));
  EXPECT_THAT(targets[1].linkopts, IsEmpty());
}

TEST(ParseWrapManifest, ReadsWhyABinaryDoesNotCount) {
  Problems problems;
  std::vector<WrapTarget> targets = ParseWrapManifest(
      "binary\t//a:x\ta/x\nuncounted\t//a:x\tnot a gtest binary\n"
      "binary\t//a:y\ta/y\n",
      problems);
  EXPECT_THAT(problems, IsEmpty());
  ASSERT_EQ(targets.size(), 2);
  EXPECT_EQ(targets[0].uncounted, "not a gtest binary");
  EXPECT_THAT(targets[1].uncounted, IsEmpty());
}

TEST(ParseWrapManifest, ReadsTheMacroThatMadeABinary) {
  Problems problems;
  std::vector<WrapTarget> targets = ParseWrapManifest(
      "binary\t//a:x\ta/x\ngenerator\t//a:x\twrapped_qemu_cc_test\n"
      "binary\t//a:y\ta/y\ngenerator\t//a:y\t\n",
      problems);
  EXPECT_THAT(problems, IsEmpty());
  ASSERT_EQ(targets.size(), 2);
  EXPECT_EQ(targets[0].generator, "wrapped_qemu_cc_test");
  EXPECT_THAT(targets[1].generator, IsEmpty());
}

TEST(ParseWrapManifest, MalformedLinesAreProblems) {
  Problems problems;
  ParseWrapManifest("binary\tonly-two\nlinkopt\t//a:z\tf\nnoise\t1\t2\n",
                    problems);
  std::vector<std::string> texts = Texts(problems);
  ASSERT_EQ(texts.size(), 3);
  EXPECT_EQ(texts[0],
            "manifest line is not three fields: binary\tonly-two; fix: make "
            "wrap_manifest in tools/wrap_binaries.bzl write each line as "
            "KIND<TAB>label<TAB>value; see tools/wrap_binds.h");
  EXPECT_EQ(texts[1],
            "manifest line of kind linkopt names //a:z before its binary "
            "line; fix: make wrap_manifest in tools/wrap_binaries.bzl write "
            "the binary line of a label before its other lines; see "
            "tools/wrap_binds.h");
  EXPECT_EQ(texts[2],
            "manifest line of unknown kind: noise\t1\t2; fix: make "
            "wrap_manifest in tools/wrap_binaries.bzl write only the kinds "
            "binary, linkopt, uncounted and generator; see "
            "tools/wrap_binds.h");
}

TEST(CheckWrapList, ListMatchingTheQueryIsClean) {
  EXPECT_THAT(CheckWrapList({{.label = "//a:x", .path = "a/x", .linkopts = {}},
                             {.label = "//a:y", .path = "a/y", .linkopts = {}}},
                            {"//a:y", "//a:x"}),
              IsEmpty());
}

TEST(CheckWrapList, AWrapTargetNotListedIsNamed) {
  std::vector<std::string> problems =
      Texts(CheckWrapList({{.label = "//a:x", .path = "a/x", .linkopts = {}}},
                          {"//a:x", "//b:new_test_bin"}));
  ASSERT_EQ(problems.size(), 1);
  EXPECT_EQ(problems[0],
            "target //b:new_test_bin has --wrap linkopts and is not in "
            "WRAP_BINARIES (tools/BUILD.bazel), so its wraps are unchecked; "
            "fix: add //b:new_test_bin to WRAP_BINARIES in "
            "tools/BUILD.bazel; see tools/BUILD.bazel");
}

TEST(CheckWrapList, AListedTargetWithNoWrapIsNamed) {
  std::vector<std::string> problems = Texts(
      CheckWrapList({{.label = "//a:x", .path = "a/x", .linkopts = {}},
                     {.label = "//a:gone", .path = "a/gone", .linkopts = {}}},
                    {"//a:x"}));
  ASSERT_EQ(problems.size(), 1);
  EXPECT_EQ(problems[0],
            "WRAP_BINARIES lists //a:gone, which has no --wrap linkopts or is "
            "no cc rule of a test's closure; fix: delete //a:gone from "
            "WRAP_BINARIES in tools/BUILD.bazel; see tools/BUILD.bazel");
}

}  // namespace
}  // namespace dcfs
