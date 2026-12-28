// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Each way for dcfs to leave what LGPL 2.1 leaves unrestricted, and what the
// check says of it.
#include "tools/licence_use/policy.h"

#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "bedrock/testonly/case_name.h"
#include "gmock/gmock.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

constexpr std::string_view kHeader = "../+http_archive+lib/lib.h";
constexpr std::string_view kLgpl = "// SPDX-License-Identifier: LGPL-2.1\n";

TEST(HeaderUsesPolicyTest, LayoutsNumbersAndTenLinesPass) {
  EXPECT_THAT(CheckHeaderUses("includes | lgpl | lib.h | a.cc\n"
                              "defines | lib.h | function | lib_long\n"
                              "uses | lib.h | enum | lib_mode | 1 | a.cc\n"
                              "uses | lib.h | function | lib_gen | 10 | a.cc\n"
                              "uses | lib.h | macro | LIB_CALL | 10 | a.cc\n"
                              "uses | lib.h | number | LIB_ONE | 1 | a.cc\n"
                              "uses | lib.h | struct | lib_stat | 1 | a.cc\n"
                              "uses | lib.h | type | lib_t | 1 | a.cc\n"),
              IsEmpty());
}

TEST(HeaderUsesPolicyTest, ElevenLinesAreRefused) {
  EXPECT_THAT(
      TextsOfRealRules(
          CheckHeaderUses("uses | lib.h | function | lib_long | 11 | a.cc\n"
                          "uses | lib.h | macro | LIB_LONG | 11 | b.cc\n")),
      ElementsAre(AllOf(HasSubstr("a.cc uses the function lib_long of lib.h"),
                        HasSubstr("has 11 lines")),
                  HasSubstr("b.cc uses the macro LIB_LONG")));
}

TEST(HeaderUsesPolicyTest, WhatWouldHaveToBeLinkedIsRefused) {
  EXPECT_THAT(
      TextsOfRealRules(
          CheckHeaderUses("uses | lib.h | function | lib_open | 0 | a.cc\n"
                          "uses | lib.h | other | lib_table | 1 | a.cc\n")),
      ElementsAre(HasSubstr("only declared there"),
                  HasSubstr("is no layout, number, macro or function")));
}

TEST(HeaderUsesPolicyTest, AGplHeaderIsRefusedWhateverIsUsedOfIt) {
  EXPECT_THAT(TextsOfRealRules(
                  CheckHeaderUses("includes | gpl | lib_types.h | a.cc\n")),
              ElementsAre(HasSubstr("a.cc includes lib_types.h, which is under "
                                    "the GPL")));
}

TEST(HeaderUsesPolicyTest, ARowThatCannotBeReadIsRefused) {
  EXPECT_THAT(CheckHeaderUses("uses | lib.h | struct | lib_stat | a.cc\n"
                              "uses | lib.h | struct | lib_stat | x | a.cc\n"
                              "includes | lgpl | lib.h\n"
                              "defines | lib.h | lib_stat\n"),
              SizeIs(4));
}

SourceText Source(std::string_view path, std::string_view text) {
  return {.path = std::string(path), .text = std::string(text)};
}

TEST(NoticesPolicyTest, AnLgplHeaderOfARepositoryThatIsNotLinkedPasses) {
  EXPECT_THAT(CheckNotices({{Source(kHeader, kLgpl), Source("dcfs/a.cc", ""),
                             Source("../+http_archive+other/b.c", "")}}),
              IsEmpty());
  EXPECT_THAT(CheckNotices({{Source("../+http_archive+lib/lib.hpp", kLgpl),
                             Source("../+http_archive+lib/lib.inc", kLgpl)}}),
              IsEmpty());
}

TEST(NoticesPolicyTest, AnLgplSourceIsRefusedAndSoIsItsHeader) {
  EXPECT_THAT(TextsOfRealRules(CheckNotices(
                  {{Source(kHeader, kLgpl),
                    Source("../+http_archive+lib/lib.c", kLgpl)}})),
              ElementsAre(HasSubstr("lib.h is under the LGPL"),
                          HasSubstr("lib.c is under the LGPL")));
}

TEST(NoticesPolicyTest, AnLgplHeaderInThisRepositoryIsRefused) {
  EXPECT_THAT(
      CheckNotices({{Source("dcfs/a.cc", ""), Source("dcfs/lib.h", kLgpl)}}),
      SizeIs(1));
}

TEST(NoticesPolicyTest, AGplHeaderIsRefused) {
  EXPECT_THAT(TextsOfRealRules(CheckNotices(
                  {{Source(kHeader, "// SPDX-License-Identifier: GPL-2.0")}})),
              ElementsAre(HasSubstr("is under the GPL")));
}

TEST(LgplArchivesTest, TheArchiveIsInTheHeadersPath) {
  EXPECT_THAT(LgplArchives("includes | lgpl | bin/+http_archive+lib/l.h | a\n"
                           "includes | gpl | bin/+http_archive+gpl/l.h | a\n"
                           "includes | lgpl | dcfs/l.h | a\n"
                           "includes | lgpl\n"),
              ElementsAre("lib"));
}

constexpr std::string_view kModule = R"(
http_archive(
    name = "lib",
    url = "https://example.org/lib.tar.xz",
)

http_archive(
    name = "patched",
    patches = ["//:other.patch"],
)
)";

TEST(UnpatchedTest, AnotherArchivesPatchIsNotThisOnes) {
  EXPECT_THAT(CheckUnpatched("lib", kModule), IsEmpty());
}

TEST(UnpatchedTest, AnArchiveThatIsChangedIsRefused) {
  for (std::string_view change :
       {"patches = [\"//:lib.patch\"],", "patch_cmds = [\"sed -i s/a/b/ x\"],",
        "remote_patches = {},"}) {
    EXPECT_THAT(
        TextsOfRealRules(CheckUnpatched(
            "lib", absl::StrCat("\nhttp_archive(\n    name = \"lib\",\n    ",
                                change, "\n)\n"))),
        ElementsAre(HasSubstr("the archive lib is changed by")))
        << change;
  }
}

TEST(UnpatchedTest, AnArchiveThatIsNotThereIsRefused) {
  EXPECT_THAT(CheckUnpatched("lib", "\n"), SizeIs(1));
}

constexpr std::string_view kDefines =
    "defines | lib/lib.h | struct | lib_stat\n"
    "defines | lib/lib.h | number | LIB_CALL\n"
    "defines | lib/lib.h | function | lib_gen\n";

TEST(NoCopiesTest, AUseOrAMentionIsNoCopy) {
  EXPECT_THAT(CheckNoCopies(kDefines, {.path = "a.cc",
                                       .text = R"(
      // struct lib_stat { is the library's
      /* #define LIB_CALL 1 */
      struct lib_stat;
      struct lib_stat stat = {};
      const char *text = "struct lib_stat {";
      int lib_gen(struct lib_stat *stat);
      if (lib_gen(&stat) == LIB_CALL) { f(); }
      while (g(lib_gen(&stat))) { f(); }
      )"
                                               "#define OURS LIB_CALL\n"}),
              IsEmpty());
}

TEST(NoCopiesTest, ADefinitionIsACopy) {
  EXPECT_THAT(
      TextsOfRealRules(CheckNoCopies(kDefines, {.path = "a.h",
                                                .text = "#  define LIB_CALL 1\n"
                                                        R"(
          struct lib_stat
          { int gen; };
          static inline int lib_gen(const struct lib_stat *s) { return 1; }
          )"})),
      UnorderedElementsAre(AllOf(HasSubstr("the file a.h defines lib_stat"),
                                 HasSubstr("include the header")),
                           HasSubstr("a.h defines LIB_CALL"),
                           HasSubstr("a.h defines lib_gen")));
}

class NoCopiesDefinitionTest
    : public testing::TestWithParam<bedrock::NamedInput<std::string_view>> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(NoCopiesDefinitionTest, IsReported) {
  EXPECT_THAT(CheckNoCopies(kDefines, Source("a.h", GetParam().input)),
              SizeIs(1));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, NoCopiesDefinitionTest,
    testing::Values(
        bedrock::NamedInput<std::string_view>{"AUnionIsAStructure",
                                              "union lib_stat { int i; "
                                              "};"},
        bedrock::NamedInput<std::string_view>{"AParameterListMayHoldAnother",
                                              "int lib_gen(int (*f)(int)) {}"}),
    bedrock::CaseName());

TEST(NoCopiesTest, WhatOnlyLooksLikeADefinitionIsNone) {
  for (std::string_view text :
       {"enum lib_stat { kOne };", "define LIB_CALL", "a define LIB_CALL 1",
        "lib_stat", "lib_gen(", "lib_gen()"}) {
    EXPECT_THAT(CheckNoCopies(kDefines, Source("a.cc", text)), IsEmpty())
        << text;
  }
}

TEST(NoCopiesTest, WhatIsNotEndedGoesToTheEndOfTheFileOrLine) {
  for (std::string_view text : {"// struct lib_stat {", "/* struct lib_stat {",
                                "\"struct lib_stat {"}) {
    EXPECT_THAT(CheckNoCopies(kDefines, Source("a.cc", text)), IsEmpty())
        << text;
  }
  EXPECT_THAT(
      CheckNoCopies(kDefines, Source("a.cc", "\"a\\\"b\n struct lib_stat {")),
      SizeIs(1));
}

TEST(NoCopiesTest, ARowThatCannotBeReadIsLeftToTheCheckOfTheUses) {
  EXPECT_THAT(CheckNoCopies("defines | lib.h | lib_stat\n",
                            Source("a.h", "struct lib_stat { int i; };")),
              IsEmpty());
}

}  // namespace
}  // namespace dcfs
