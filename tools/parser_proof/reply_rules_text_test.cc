// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// reply_rules_text: a rule it cannot read is an error, not a smaller header.
#include "tools/parser_proof/reply_rules_text.h"

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;

constexpr std::string_view kEnds = " | then returns -EINVAL | else goes on";

// A row of the write of an answer, whose text after `reply#N` is `rest`.
std::string Row(std::string_view kernel, std::string_view rest) {
  return absl::StrCat(kernel, " fs/fuse/dev.c:fuse_dev_do_write reply#", rest,
                      "\n");
}

std::string Rule(std::string_view kernel, std::string_view name) {
  return absl::StrCat(kernel, " rule ", name,
                      " | fs/fuse/dev.c:fuse_dev_do_write f.c:g? | words\n");
}

// The condition of the answers to an INTERRUPT.
std::string OfInterrupts(std::string_view kernel) {
  return Row(
      kernel,
      absl::StrCat("4 if `nbytes != sizeof(struct fuse_out_header)`", kEnds));
}

// The rows a kernel must have beside its conditions of every answer.
std::string KernelRows(std::string_view kernel) {
  return absl::StrCat(kernel, " op  3 FUSE_GETATTR | derived=1\n",
                      OfInterrupts(kernel), Rule(kernel, "notify-code"),
                      Rule(kernel, "answer-to-a-request"),
                      Rule(kernel, "error-is-the-header-alone"),
                      Rule(kernel, "notify-after-init"));
}

std::string Length(std::string_view kernel) {
  return Row(kernel, absl::StrCat("1 if `oh.len != nbytes`", kEnds));
}

TEST(ReplyRulesTextTest, EachConditionOfAnyKernelIsInTheHeaderOnce) {
  std::string table = absl::StrCat(
      "# fs/fuse/dev.c:fuse_dev_do_write reply#N: a comment\n",
      KernelRows("6.12"), Length("6.12"), KernelRows("7.3"), Length("7.3"),
      Row("7.3", absl::StrCat("2 if `oh.error <= -ERESTARTSYS`, which is "
                              "`oh.error <= -512`",
                              kEnds)),
      "7.3 rule other | fs/fuse/dir.c:other | words\n",
      "7.3 fs/fuse/dev.c:fuse_dev_do_write other#1 | words\n",
      "7.3 fs/fuse/dir.c:other reply#1 if `x` | then returns 0 | else goes "
      "on\n");
  EXPECT_THAT(ReplyRulesHeader(table),
              IsOkAndHolds(AllOf(HasSubstr("bool, 2> WriteRefusals("),
                                 HasSubstr("      oh.error <= -512,\n"
                                           "      oh.len != nbytes,\n"))));
}

TEST(ReplyRulesTextTest, TheOneConditionOfAnInterruptsAnswerIsLeftOut) {
  std::string known = absl::StrCat(KernelRows("7.3"), Length("7.3"));
  EXPECT_THAT(ReplyRulesHeader(known),
              IsOkAndHolds(HasSubstr("bool, 1> WriteRefusals(")));
  EXPECT_THAT(ReplyRulesHeader(absl::StrCat(known, OfInterrupts("7.3"))),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("7.3 has 2 conditions")));
  EXPECT_THAT(
      ReplyRulesHeader(absl::StrReplaceAll(known, {{OfInterrupts("7.3"), ""}})),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr("7.3 has 0 conditions")));
}

TEST(ReplyRulesTextTest, ARowOfAnotherFormIsAnError) {
  for (std::string_view rest :
       {"1 holds if `x` | then returns -EINVAL | else goes on",
        "1 if `x` | then returns -EIO | else goes on",
        "1 if `x`, or `y` | then returns -EINVAL | else goes on",
        "1 if x | then returns -EINVAL | else goes on"}) {
    EXPECT_THAT(
        ReplyRulesHeader(absl::StrCat(KernelRows("7.3"), Row("7.3", rest))),
        StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("cannot read")))
        << rest;
  }
}

// One whose checks moved into a function of their own, say.
TEST(ReplyRulesTextTest, AKernelWithoutConditionsIsAnError) {
  EXPECT_THAT(ReplyRulesHeader(absl::StrCat(KernelRows("6.12"), Length("6.12"),
                                            KernelRows("7.4"))),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("7.4 has no condition")));
  EXPECT_THAT(
      ReplyRulesHeader("7.3 fs/fuse/dir.c:f reply#1 if `x`\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("no kernel")));
}

TEST(ReplyRulesTextTest, AnotherRuleThatAPersonReadIsAnError) {
  std::string known = absl::StrCat(KernelRows("7.3"), Length("7.3"));
  EXPECT_THAT(ReplyRulesHeader(known), IsOk());
  for (const std::string &table :
       {absl::StrCat(known, Rule("7.3", "a-fifth")),
        absl::StrCat("7.3 op  3 FUSE_GETATTR | derived=1\n", Length("7.3"),
                     OfInterrupts("7.3"), Rule("7.3", "notify-code"))}) {
    EXPECT_THAT(ReplyRulesHeader(table),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr("7.3 has other rules")))
        << table;
  }
}

}  // namespace
}  // namespace dcfs
