// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The checks of tools/wrap_binds.h over fixture manifests and nm output.
#include "tools/wrap_binds.h"

#include <string>
#include <utility>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

WrapTarget Wrapping(std::vector<std::string> linkopts) {
  return {.label = "//dcfs:t_bin",
          .path = "dcfs/t_bin",
          .linkopts = std::move(linkopts)};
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

TEST(CheckWrapBinary, BothDefinedIsClean) {
  EXPECT_THAT(
      CheckWrapBinary(Wrapping({"-Wl,--wrap=read"}), ReadNmSymbols(kNm)),
      IsEmpty());
}

TEST(CheckWrapBinary, RealImportedByADynamicLinkIsClean) {
  EXPECT_THAT(CheckWrapBinary(Wrapping({"-Wl,--wrap=write"}),
                              ReadNmSymbols("__wrap_write T 1 1\nwrite U\n")),
              IsEmpty());
}

TEST(CheckWrapBinary, RealMissingNamesTheWrap) {
  std::vector<std::string> problems = CheckWrapBinary(
      Wrapping({"-Wl,--wrap=_ZN3foo3barEv"}),
      ReadNmSymbols("__wrap__ZN3foo3barEv T 1 1\n_ZN3foo3barEi T 2 1\n"));
  ASSERT_EQ(problems.size(), 1);
  EXPECT_THAT(problems[0], HasSubstr("//dcfs:t_bin"));
  EXPECT_THAT(problems[0], HasSubstr("--wrap=_ZN3foo3barEv"));
  EXPECT_THAT(problems[0], HasSubstr("not in the binary"));
}

TEST(CheckWrapBinary, WrapperMissingNamesTheWrapper) {
  std::vector<std::string> problems = CheckWrapBinary(
      Wrapping({"-Wl,--wrap=read"}), ReadNmSymbols("read T 1 1\n"));
  ASSERT_EQ(problems.size(), 1);
  EXPECT_THAT(problems[0], HasSubstr("no defined __wrap_read"));
}

TEST(CheckWrapBinary, StaleNameOnBothSidesIsStillCaught) {
  // The rename case: the flag and the wrapper agree on a name that no longer
  // exists, and the wrapper never calls the real function.
  std::vector<std::string> problems =
      CheckWrapBinary(Wrapping({"-Wl,--wrap=old"}),
                      ReadNmSymbols("__wrap_old T 1 1\nnew T 2 1\n"));
  ASSERT_EQ(problems.size(), 1);
  EXPECT_THAT(problems[0], HasSubstr("--wrap=old names a symbol"));
}

TEST(CheckWrapBinary, WrapperWithNoFlagIsAProblem) {
  std::vector<std::string> problems = CheckWrapBinary(
      Wrapping({"-Wl,--wrap=read"}),
      ReadNmSymbols("read T 1 1\n__wrap_read T 2 1\n__wrap_stat T 3 1\n"));
  ASSERT_EQ(problems.size(), 1);
  EXPECT_THAT(problems[0], HasSubstr("defines __wrap_stat"));
  EXPECT_THAT(problems[0], HasSubstr("--wrap=stat"));
}

TEST(CheckWrapBinary, LibmsOwnScalbnWrappersAreNotAsked) {
  EXPECT_THAT(CheckWrapBinary(Wrapping({"-Wl,--wrap=read"}),
                              ReadNmSymbols("read T 1 1\n__wrap_read T 2 1\n"
                                            "__wrap_scalbn T 3 1\n"
                                            "__wrap_scalbnf T 4 1\n"
                                            "__wrap_scalbnl T 5 1\n")),
              IsEmpty());
}

TEST(CheckWrapBinary, ALookalikeOfLibmsWrapperIsStillAsked) {
  std::vector<std::string> problems = CheckWrapBinary(
      Wrapping({"-Wl,--wrap=read"}),
      ReadNmSymbols("read T 1 1\n__wrap_read T 2 1\n__wrap_scalbnx T 3 1\n"));
  ASSERT_EQ(problems.size(), 1);
  EXPECT_THAT(problems[0], HasSubstr("has no -Wl,--wrap=scalbnx"));
}

TEST(CheckWrapBinary, AUndefinedWrapperDoesNotCount) {
  std::vector<std::string> problems =
      CheckWrapBinary(Wrapping({"-Wl,--wrap=read"}),
                      ReadNmSymbols("read T 1 1\n__wrap_read U\n"));
  ASSERT_EQ(problems.size(), 1);
  EXPECT_THAT(problems[0], HasSubstr("no defined __wrap_read"));
}

TEST(WrappedNames, AcceptsTheFourSpellings) {
  std::vector<std::string> problems;
  EXPECT_THAT(WrappedNames(Wrapping({"-Wl,--wrap=a", "-Wl,--wrap,b",
                                     "-Wl,-wrap=c", "-Wl,-wrap,d"}),
                           problems),
              ElementsAre("a", "b", "c", "d"));
  EXPECT_THAT(problems, IsEmpty());
}

TEST(WrappedNames, AFormItCannotSeeIsAProblem) {
  std::vector<std::string> problems;
  EXPECT_THAT(
      WrappedNames(Wrapping({"--wrap=a", "-Wl,--wrap=", "-Wl,--wrap=a,b"}),
                   problems),
      IsEmpty());
  ASSERT_EQ(problems.size(), 3);
  EXPECT_THAT(problems[0], HasSubstr("cannot see"));
}

TEST(ParseWrapManifest, ReadsBinariesAndTheirLinkopts) {
  std::vector<std::string> problems;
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

TEST(ParseWrapManifest, MalformedLinesAreProblems) {
  std::vector<std::string> problems;
  ParseWrapManifest("binary\tonly-two\nlinkopt\t//a:z\tf\nnoise\t1\t2\n",
                    problems);
  ASSERT_EQ(problems.size(), 3);
  EXPECT_THAT(problems[0], HasSubstr("three fields"));
  EXPECT_THAT(problems[1], HasSubstr("before its binary"));
  EXPECT_THAT(problems[2], HasSubstr("unknown kind"));
}

TEST(CheckWrapList, ListMatchingTheQueryIsClean) {
  EXPECT_THAT(CheckWrapList({{.label = "//a:x", .path = "a/x", .linkopts = {}},
                             {.label = "//a:y", .path = "a/y", .linkopts = {}}},
                            {"//a:y", "//a:x"}),
              IsEmpty());
}

TEST(CheckWrapList, AWrapTargetNotListedIsNamed) {
  std::vector<std::string> problems =
      CheckWrapList({{.label = "//a:x", .path = "a/x", .linkopts = {}}},
                    {"//a:x", "//b:new_test_bin"});
  ASSERT_EQ(problems.size(), 1);
  EXPECT_THAT(problems[0], HasSubstr("//b:new_test_bin"));
  EXPECT_THAT(problems[0], HasSubstr("not in WRAP_BINARIES"));
}

TEST(CheckWrapList, AListedTargetWithNoWrapIsNamed) {
  std::vector<std::string> problems =
      CheckWrapList({{.label = "//a:x", .path = "a/x", .linkopts = {}},
                     {.label = "//a:gone", .path = "a/gone", .linkopts = {}}},
                    {"//a:x"});
  ASSERT_EQ(problems.size(), 1);
  EXPECT_THAT(problems[0], HasSubstr("lists //a:gone"));
}

}  // namespace
}  // namespace dcfs
