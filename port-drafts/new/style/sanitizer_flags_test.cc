// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/style/sanitizer_flags.h"

#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;

constexpr std::string_view kStyleBzl =
    "_SANITIZER_COPTS = {\n"
    "    \"asan\": [\n"
    "        \"-fsanitize=address\",\n"
    "        \"-g\",\n"
    "    ],\n"
    "    # A comment.\n"
    "    \"ubsan\": [\n"
    "        \"-fsanitize=undefined\",\n"
    "    ],\n"
    "    \"msan\": [\n"
    "        \"-fsanitize=memory\",\n"
    "    ],\n"
    "}\n";
constexpr std::string_view kStyleRc =
    "build:asan --copt -fsanitize=address\n"
    "build:asan --copt -g\n"
    "build:asan --linkopt -x\n"
    "build:ubsan --copt -fsanitize=undefined\n"
    "build:msan --copt -fsanitize=memory\n";

TEST(StyleFlagProblemsTest, TheSameFlagsHaveNone) {
  EXPECT_THAT(StyleFlagProblems(kStyleBzl, kStyleRc), IsEmpty());
}

TEST(StyleFlagProblemsTest, NamesTheConfigurationThatDiffers) {
  EXPECT_THAT(StyleFlagProblems(
                  kStyleBzl,
                  absl::StrReplaceAll(kStyleRc, {{"undefined", "vptr"}})),
              ElementsAre(HasSubstr("[ubsan]")));
  EXPECT_THAT(StyleFlagProblems(
                  kStyleBzl, absl::StrCat(kStyleRc, "build:msan --copt -g\n")),
              ElementsAre(HasSubstr("[msan]")));
}

TEST(StyleFlagProblemsTest, AFileWithNoListIsRefused) {
  EXPECT_THAT(StyleFlagProblems("", kStyleRc), SizeIs(1));
}

constexpr std::string_view kSanitizedBzl =
    "SANITIZER_COPTS = {\n"
    "    \"asan\": [\n"
    "        \"-fsanitize=address\",\n"
    "    ],\n"
    "    \"ubsan\": [\n"
    "        \"-fsanitize=undefined\",\n"
    "    ],\n"
    "}\n"
    "\n"
    "SANITIZER_LINKOPTS = {\n"
    "    \"asan\": [\n"
    "        \"-fsanitize=address\",\n"
    "    ],\n"
    "    \"ubsan\": [\n"
    "        \"-fsanitize=undefined\",\n"
    "        \"-x\",\n"
    "    ],\n"
    "}\n";
constexpr std::string_view kSanitizedRc =
    "build:asan --copt -fsanitize=address\n"
    "build:asan --linkopt -fsanitize=address\n"
    "build:asan --strip=never\n"
    "build:asan --//tools/build_settings:sanitizer=asan\n"
    "build:ubsan --copt -fsanitize=undefined\n"
    "build:ubsan --linkopt -fsanitize=undefined\n"
    "build:ubsan --linkopt -x\n"
    "build:ubsan --strip=never\n"
    "build:ubsan --//tools/build_settings:sanitizer=ubsan\n";

TEST(SanitizedTransitionProblemsTest, TheSameFlagsHaveNone) {
  EXPECT_THAT(SanitizedTransitionProblems(kSanitizedBzl, kSanitizedRc),
              IsEmpty());
}

TEST(SanitizedTransitionProblemsTest, NamesTheTableThatDiffers) {
  EXPECT_THAT(SanitizedTransitionProblems(
                  kSanitizedBzl,
                  absl::StrReplaceAll(kSanitizedRc,
                                      {{"--copt -fsanitize=undefined",
                                        "--copt -g"}})),
              ElementsAre(HasSubstr("SANITIZER_COPTS[ubsan]")));
  EXPECT_THAT(SanitizedTransitionProblems(
                  kSanitizedBzl,
                  absl::StrCat(kSanitizedRc, "build:asan --linkopt -y\n")),
              ElementsAre(HasSubstr("SANITIZER_LINKOPTS[asan]")));
}

TEST(SanitizedTransitionProblemsTest, NamesALineItDoesNotReproduce) {
  for (std::string_view line :
       {"build:asan --features=asan", "build:ubsan --define=x=y",
        "build:asan --per_file_copt=a@-O0", "build:asan --host_copt -g",
        "build:ubsan --strip=sometimes", "build:asan --copt=-fno-foo",
        "build:asan --//tools/build_settings:sanitizer=ubsan"}) {
    EXPECT_THAT(SanitizedTransitionProblems(
                    kSanitizedBzl, absl::StrCat(kSanitizedRc, line, "\n")),
                ElementsAre(HasSubstr(line)));
  }
}

TEST(SanitizedTransitionProblemsTest, AFileWithNoTablesIsRefused) {
  EXPECT_THAT(SanitizedTransitionProblems("", kSanitizedRc), SizeIs(2));
}

constexpr std::string_view kUnsanitizedBzl =
    "_MSAN_COPTS = [\n"
    "    \"-fsanitize=memory\",\n"
    "    \"-g\",\n"
    "]\n"
    "\n"
    "_MSAN_LINKOPTS = [\n"
    "    \"-fsanitize=memory\",\n"
    "]\n";
constexpr std::string_view kUnsanitizedRc =
    "build:msan --strip=never\n"
    "build:msan --copt -fsanitize=memory\n"
    "build:msan --copt -g\n"
    "build:msan --linkopt -fsanitize=memory\n"
    "build:msan --custom_malloc=//x:y\n"
    "build:msan --//tools/build_settings:sanitizer=msan\n"
    "test:msan --test_env=MSAN_OPTIONS=a=b\n";

TEST(UnsanitizedTransitionProblemsTest, TheSameFlagsHaveNone) {
  EXPECT_THAT(UnsanitizedTransitionProblems(kUnsanitizedBzl, kUnsanitizedRc),
              IsEmpty());
}

TEST(UnsanitizedTransitionProblemsTest, NamesTheListThatDiffers) {
  EXPECT_THAT(UnsanitizedTransitionProblems(
                  kUnsanitizedBzl,
                  absl::StrCat(kUnsanitizedRc, "build:msan --copt -fx\n")),
              ElementsAre(HasSubstr("_MSAN_COPTS")));
  EXPECT_THAT(UnsanitizedTransitionProblems(
                  kUnsanitizedBzl,
                  absl::StrCat(kUnsanitizedRc, "build:msan --linkopt -x\n")),
              ElementsAre(HasSubstr("_MSAN_LINKOPTS")));
}

TEST(UnsanitizedTransitionProblemsTest, NamesALineItDoesNotReproduce) {
  for (std::string_view line :
       {"build:msan --features=x", "build:msan --define=a=b",
        "test:msan --copt -DX", "common:msan --linkopt -x",
        "coverage:msan --custom_malloc=//a:b", "test:msan --copt=-DY"}) {
    EXPECT_THAT(UnsanitizedTransitionProblems(
                    kUnsanitizedBzl, absl::StrCat(kUnsanitizedRc, line, "\n")),
                ElementsAre(HasSubstr(line)));
  }
}

TEST(UnsanitizedTransitionProblemsTest, AFileWithNoListsIsRefused) {
  EXPECT_THAT(UnsanitizedTransitionProblems("", kUnsanitizedRc), SizeIs(2));
}

TEST(SanitizerFlagsTest, TheRepositoryAgrees) {
  ASSERT_OK_AND_ASSIGN(std::string bazelrc,
                       ReadFileToString(ScriptPathFromEnv("BAZELRC")));
  ASSERT_OK_AND_ASSIGN(std::string style,
                       ReadFileToString(ScriptPathFromEnv("STYLE_BZL")));
  ASSERT_OK_AND_ASSIGN(std::string sanitized,
                       ReadFileToString(ScriptPathFromEnv("SANITIZED_BZL")));
  ASSERT_OK_AND_ASSIGN(std::string unsanitized,
                       ReadFileToString(ScriptPathFromEnv("UNSANITIZED_BZL")));
  EXPECT_THAT(StyleFlagProblems(style, bazelrc), IsEmpty());
  EXPECT_THAT(SanitizedTransitionProblems(sanitized, bazelrc), IsEmpty());
  EXPECT_THAT(UnsanitizedTransitionProblems(unsanitized, bazelrc), IsEmpty());
}

}  // namespace
}  // namespace dcfs
