// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/model_checks.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr std::string_view kGoodRow =
    "widget | widget/main | formal/widget.tla | formal/WidgetTrace.tla\n";

// What the check says of the list `rows`, where the trace spec has the line
// `EXTENDS extends`.
std::vector<std::string> Models(std::string_view rows,
                                std::string_view extends = "widget, Json") {
  return TextsOfRealRules(FormalModelRegistry(SourceTree(
      {{std::string(kModelsList), absl::StrCat("# known\n\n", rows)},
       {"widget/main", ""},
       {"widget/more.cc", ""},
       {"formal/widget.tla", ""},
       {"formal/WidgetTrace.tla", absl::StrCat("EXTENDS ", extends, "\n")},
       {"tools/widget.tla", ""}})));
}

TEST(FormalModelRegistry, TakesAComponentWithAModelAndATraceSpec) {
  EXPECT_THAT(Models(kGoodRow), IsEmpty());
}

TEST(FormalModelRegistry, WantsAModelATraceSpecOrAGap) {
  EXPECT_THAT(Models("gadget | widget/main | - | -\n"),
              ElementsAre(HasSubstr("lists gadget with no model and no gap")));
  EXPECT_THAT(
      Models("gadget | widget/main | formal/widget.tla | -\n"),
      ElementsAre(HasSubstr("lists gadget with no trace spec and no gap")));
  for (std::string_view model : {"-", "formal/widget.tla"}) {
    EXPECT_THAT(Models(absl::StrCat("gadget | widget/main | ", model,
                                    " | -\ngap: gadget | no recorder emits its "
                                    "events\n")),
                IsEmpty())
        << model;
  }
}

TEST(FormalModelRegistry, RefusesATraceSpecWithoutAModel) {
  EXPECT_THAT(Models("gadget | widget/main | - | formal/WidgetTrace.tla\n"),
              ElementsAre(HasSubstr("but no model for it to extend")));
}

TEST(FormalModelRegistry, WantsAGapToSayWhy) {
  for (std::string_view gap : {"gap: gadget", "gap: gadget |",
                               "gap: gadget |   ", "gap: gadget | not yet"}) {
    EXPECT_THAT(
        Models(absl::StrCat("gadget | widget/main | - | -\n", gap, "\n")),
        ElementsAre(HasSubstr("txt:4: has a gap without a reason for gadget"),
                    HasSubstr("with no model and no gap")))
        << gap;
  }
}

TEST(FormalModelRegistry, WantsAGapToBeNeeded) {
  constexpr std::string_view kReason = " | the model is not written\n";
  EXPECT_THAT(Models(absl::StrCat(kGoodRow, "gap: widget", kReason)),
              ElementsAre(HasSubstr("has a gap for widget, which has a model "
                                    "and a trace spec")));
  EXPECT_THAT(Models(absl::StrCat(kGoodRow, "gap: ghost", kReason)),
              ElementsAre(HasSubstr("has a gap for ghost, which is no "
                                    "component")));
  EXPECT_THAT(
      Models(absl::StrCat("gadget | widget/main | - | -\n", "gap: gadget",
                          kReason, "gap: gadget", kReason)),
      ElementsAre(HasSubstr("has a second gap for gadget")));
}

TEST(FormalModelRegistry, WantsTheFilesOfFormalThatARowNames) {
  constexpr std::string_view kGap = "\ngap: gadget | it is not written yet\n";
  EXPECT_THAT(
      Models(absl::StrCat("gadget | widget/main | formal/gone.tla | -", kGap)),
      ElementsAre(HasSubstr("with the model formal/gone.tla, which does not "
                            "exist")));
  EXPECT_THAT(
      Models(absl::StrCat("gadget | widget/main | formal/widget.tla | "
                          "formal/Gone.tla",
                          kGap)),
      ElementsAre(HasSubstr("with the trace spec formal/Gone.tla, which does "
                            "not exist")));
  for (std::string_view path :
       {"tools/widget.tla", "formal/widget.txt", "formal/more/widget.tla"}) {
    EXPECT_THAT(Models(absl::StrCat("gadget | widget/main | ", path,
                                    " | formal/WidgetTrace.tla\n")),
                ElementsAre(HasSubstr("which is no formal/<module>.tla")))
        << path;
  }
}

TEST(FormalModelRegistry, WantsTheTraceSpecToExtendTheModel) {
  for (std::string_view extends :
       {"other, Json", "widget_more, Json", "other \\* widget",
        "other\n(* EXTENDS widget *)\n\\* EXTENDS widget"}) {
    EXPECT_THAT(Models(kGoodRow, extends),
                ElementsAre(HasSubstr("does not name the model widget")))
        << extends;
  }
}

TEST(FormalModelRegistry, WantsEachSourceToBeThere) {
  for (std::string_view source :
       {"widget/m*.cc, widget", "widget/mai?", "*/main"}) {
    EXPECT_THAT(Models(absl::StrCat("widget | ", source,
                                    " | formal/widget.tla | "
                                    "formal/WidgetTrace.tla\n")),
                IsEmpty())
        << source;
  }
  for (std::string_view source : {"widget/main, widget/gone", "widget/none_*",
                                  "widget/main,", "*main", "widget/main/x"}) {
    EXPECT_THAT(Models(absl::StrCat("widget | ", source,
                                    " | formal/widget.tla | "
                                    "formal/WidgetTrace.tla\n")),
                ElementsAre(HasSubstr("lists widget with the source ")))
        << source;
  }
  EXPECT_THAT(Models("gadget | widget/gone | - | -\n"
                     "gap: gadget | it is not written yet\n"),
              ElementsAre(HasSubstr("with the source widget/gone")));
}

TEST(FormalModelRegistry, WantsAComponent) {
  EXPECT_THAT(Models(""), ElementsAre(HasSubstr("lists no component")));
  EXPECT_THAT(TextsOfRealRules(FormalModelRegistry(SourceTree({}))),
              ElementsAre(HasSubstr("lists no component")));
}

TEST(FormalModelRegistry, WantsOneWholeRowForAComponent) {
  EXPECT_THAT(Models(absl::StrCat(kGoodRow, kGoodRow)),
              ElementsAre(HasSubstr("txt:4: has a second row for widget")));
  EXPECT_THAT(Models(absl::StrCat(kGoodRow, "gadget | widget/main\n",
                                  "gadget | | | \n")),
              ElementsAre(HasSubstr("trace spec`, for gadget"),
                          HasSubstr("trace spec`, for gadget")));
}

TEST(TlaExtends, ReadsCodeAlone) {
  EXPECT_EQ(TlaExtends("(* EXTENDS no *)\n\\* EXTENDS no\nEXTENDS gate, Json "
                       "\n"),
            "gate, Json");
  EXPECT_EQ(TlaExtends("(* a (* b *) EXTENDS no *)\n  EXTENDS gate"), "gate");
  EXPECT_EQ(TlaExtends("x == \"(*\"\nEXTENDS gate\n"), "gate");
  for (std::string_view text :
       {"", "(* EXTENDS gate *)\n", "(* open\nEXTENDS gate\n",
        "\\* EXTENDS gate", "\"open\nEXTENDS gate\n"}) {
    EXPECT_EQ(TlaExtends(text), "") << text;
  }
}

}  // namespace
}  // namespace dcfs
