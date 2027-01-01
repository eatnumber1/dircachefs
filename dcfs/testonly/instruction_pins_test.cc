// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/instruction_pins.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;
using ::testing::StartsWith;

// A pin, and the counts around it that the policy (1%) separates.
constexpr uint64_t kPinned = 10000;
constexpr uint64_t kPercentBase = 100;
constexpr uint64_t kOnePercent =
    kPinned * kInstructionPolicyPercent / kPercentBase;
constexpr uint64_t kAtTheLimitAbove = kPinned + kOnePercent;
constexpr uint64_t kPastTheLimitAbove = kAtTheLimitAbove + 1;
constexpr uint64_t kAtTheLimitBelow = kPinned - kOnePercent;
constexpr uint64_t kPastTheLimitBelow = kAtTheLimitBelow - 1;

// Counts of functions in a profile.
constexpr uint64_t kBusy = 600;
constexpr uint64_t kQuiet = 400;
constexpr uint64_t kMoved = 5000;
constexpr uint64_t kMovedTo = 5600;
constexpr uint64_t kSmall = 100;
// The functions of a profile that has more than the pins keep.
constexpr uint64_t kManyFunctions = 30;

// A dump as callgrind writes it with --compress-strings=no --compress-pos=no:
// `ServeMessage` runs 40 instructions of its own and calls `walk` (60
// inclusive); `loop` is the test's own code (7), which calls `ServeMessage`
// (100 inclusive, as the line after `calls=` says).
constexpr std::string_view kDump = R"(# callgrind format
version: 1
creator: callgrind-3.27.1
desc: Trigger: Client Request: getattr
events: Ir
totals: 107

ob=/test/run
fl=/x/serve.cc
fn=dcfs::SessionLoop::ServeMessage(std::span<char const>)
10 40
cfn=walk()
calls=2 0
11 60

fl=/x/walk.cc
fn=walk()
5 60

fl=/x/test.cc
fn=Test::loop()
20 7
cfn=dcfs::SessionLoop::ServeMessage(std::span<char const>)
calls=1 0
21 100
)";
constexpr uint64_t kDumpTotal = 107;
constexpr uint64_t kDumpServed = 100;
constexpr uint64_t kDumpWalk = 60;
constexpr uint64_t kDumpLoop = 7;
constexpr uint64_t kDumpServeSelf = 40;

constexpr std::string_view kLoopEntry = "dcfs::SessionLoop::ServeMessage(";

// The test's own code, as the guest test names it.
constexpr std::array<std::string_view, 3> kTestOnly = {"__wrap_",
                                                       "Hook::", "testing::"};
constexpr std::array<std::string_view, 1> kTrampolines = {"__wrap_"};
constexpr std::array<std::string_view, 2> kHooks = {"Hook::Known(",
                                                    "Hook::Inner("};

CountedCode Code() {
  return CountedCode{.loop_entry = kLoopEntry,
                     .test_only = kTestOnly,
                     .trampolines = kTrampolines,
                     .hooks = kHooks};
}

// ServeMessage (40 of its own) calls `walk` (60 inclusive) and the
// production `Send` (100 inclusive), which calls the test's hook
// `Hook::Known` (30 inclusive: 20 of its own and 10 in `memcpy`) and `open`
// through the trampoline `__wrap_open` (5 of its own, then `open`: 50
// inclusive). `Hook::Known` is also called through the trampoline.
constexpr std::string_view kDumpWithHooks =
    R"(desc: Trigger: Client Request: create
events: Ir
totals: 197

fn=Test::loop()
20 7
cfn=dcfs::SessionLoop::ServeMessage(std::span<char const>)
calls=1 0
21 220

fn=dcfs::SessionLoop::ServeMessage(std::span<char const>)
10 40
cfn=walk()
calls=2 0
11 60
cfn=Send()
calls=1 0
12 120

fn=walk()
5 60

fn=Send()
6 5
cfn=Hook::Known(int)
calls=1 0
7 30
cfn=__wrap_open
calls=1 0
8 85

fn=Hook::Known(int)
9 20
cfn=memcpy
calls=1 0
10 10

fn=memcpy
11 10

fn=__wrap_open
12 5
cfn=Hook::Known(int)
calls=1 0
13 30
cfn=open
calls=1 0
14 50

fn=open
15 50
)";
constexpr uint64_t kHooksServed = 220;
// 30 (the hook, from Send) + 30 (the hook, from the trampoline) + 5 (the
// trampoline's own instructions).
constexpr uint64_t kHooksTestCode = 65;
constexpr uint64_t kOpenSelf = 50;
// `Hook::Known` (40 inclusive: 10 of its own and `Plain` 30) calls the
// production function `Plain` (30 inclusive: 5 of its own and `Hook::Inner`
// 25), which calls another hook, `Hook::Inner` (25: 15 of its own and the
// trampoline `__wrap_read`, 10 inclusive: 4 of its own, then `read` 6). The
// outer hook's cost holds the inner one and the trampoline: counted once.
constexpr std::string_view kNestedDump =
    R"(desc: Trigger: Client Request: create
events: Ir
totals: 150

fn=Test::loop()
1 0
cfn=dcfs::SessionLoop::ServeMessage(std::span<char const>)
calls=1 0
2 100

fn=dcfs::SessionLoop::ServeMessage(std::span<char const>)
10 20
cfn=Hook::Known(int)
calls=1 0
11 40
cfn=walk()
calls=1 0
12 40

fn=walk()
5 40

fn=Hook::Known(int)
6 10
cfn=Plain()
calls=1 0
7 30

fn=Plain()
8 5
cfn=Hook::Inner()
calls=1 0
9 25

fn=Hook::Inner()
10 15
cfn=__wrap_read
calls=1 0
11 10

fn=__wrap_read
12 4
cfn=read
calls=1 0
13 6

fn=read
14 6
)";
constexpr uint64_t kNestedServed = 100;
// Only the outer hook's 40.
constexpr uint64_t kNestedTestCode = 40;

constexpr std::string_view kSneakyDump =
    R"(desc: Trigger: Client Request: create
events: Ir
totals: 100

fn=Test::loop()
1 0
cfn=dcfs::SessionLoop::ServeMessage(std::span<char const>)
calls=1 0
2 100

fn=dcfs::SessionLoop::ServeMessage(std::span<char const>)
10 4
cfn=Hook::Sneaky()
calls=1 0
11 96

fn=Hook::Sneaky()
12 96
)";

OperationProfile Profile(const std::string &name, uint64_t served,
                         const absl::btree_map<std::string, uint64_t> &self) {
  return OperationProfile{.name = name,
                          .served = served,
                          .total = served,
                          .self = self,
                          .unexpected = {}};
}

TEST(InstructionPinsTest, ADumpGivesTheLoopsInclusiveCostAndEachFunctionsOwn) {
  ASSERT_OK_AND_ASSIGN(OperationProfile profile,
                       ParseCallgrindDump(kDump, Code()));
  EXPECT_EQ(profile.name, "getattr");
  EXPECT_EQ(profile.total, kDumpTotal);
  EXPECT_EQ(profile.served, kDumpServed);
  EXPECT_EQ(profile.self.at("walk()"), kDumpWalk);
  EXPECT_EQ(profile.self.at("Test::loop()"), kDumpLoop);
  EXPECT_EQ(
      profile.self.at("dcfs::SessionLoop::ServeMessage(std::span<char const>)"),
      kDumpServeSelf);
}

TEST(InstructionPinsTest, ADumpWithNoTriggerIsRefused) {
  EXPECT_THAT(ParseCallgrindDump("totals: 5\n", Code()),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(InstructionPinsTest, TheTestsOwnHooksAndTrampolinesAreNotCounted) {
  ASSERT_OK_AND_ASSIGN(OperationProfile profile,
                       ParseCallgrindDump(kDumpWithHooks, Code()));
  EXPECT_EQ(profile.test_code, kHooksTestCode);
  EXPECT_EQ(profile.served, kHooksServed - kHooksTestCode);
  EXPECT_THAT(profile.unexpected, IsEmpty());
  // The test's own functions are not in the profile of what moved.
  EXPECT_EQ(profile.self.count("Hook::Known(int)"), 0u);
  EXPECT_EQ(profile.self.count("__wrap_open"), 0u);
  EXPECT_EQ(profile.self.at("open"), kOpenSelf);
}

TEST(InstructionPinsTest, EditingAHookDoesNotMoveTheCount) {
  // The hook of kDumpWithHooks with 100 more instructions of its own, both
  // times the loop calls it: the same count.
  std::string heavier =
      absl::StrReplaceAll(kDumpWithHooks, {{"9 20\n", "9 120\n"},
                                           {"7 30\n", "7 130\n"},
                                           {"13 30\n", "13 130\n"},
                                           {"21 220\n", "21 420\n"},
                                           {"12 120\n", "12 320\n"},
                                           {"8 85\n", "8 185\n"}});
  ASSERT_OK_AND_ASSIGN(OperationProfile before,
                       ParseCallgrindDump(kDumpWithHooks, Code()));
  ASSERT_OK_AND_ASSIGN(OperationProfile after,
                       ParseCallgrindDump(heavier, Code()));
  EXPECT_EQ(after.served, before.served);
}

TEST(InstructionPinsTest,
     TestCodeBelowAHookThroughAPlainFunctionIsCountedOnce) {
  ASSERT_OK_AND_ASSIGN(OperationProfile profile,
                       ParseCallgrindDump(kNestedDump, Code()));
  EXPECT_EQ(profile.test_code, kNestedTestCode);
  EXPECT_EQ(profile.served, kNestedServed - kNestedTestCode);
  EXPECT_THAT(profile.unexpected, IsEmpty());
}

TEST(InstructionPinsTest, ATestFunctionThatIsNoKnownHookIsNamed) {
  ASSERT_OK_AND_ASSIGN(OperationProfile profile,
                       ParseCallgrindDump(kSneakyDump, Code()));
  EXPECT_THAT(profile.unexpected, ElementsAre("Hook::Sneaky()"));
}

TEST(InstructionPinsTest, PinsRoundTrip) {
  constexpr std::array<std::string_view, 2> kOrder = {"getattr", "create"};
  absl::btree_map<std::string, OperationProfile> measured;
  measured["getattr"] =
      Profile("getattr", kPinned, {{"a()", kBusy}, {"b()", kQuiet}});
  measured["create"] = Profile("create", kMoved, {{"c()", kMoved}});
  std::string text = RenderPins("# header\n", kOrder, {}, measured);
  ASSERT_OK_AND_ASSIGN(auto pins, ParsePins(text));
  ASSERT_THAT(pins, SizeIs(kOrder.size()));
  EXPECT_EQ(pins.at("getattr").served, kPinned);
  ASSERT_THAT(pins.at("getattr").top, SizeIs(kOrder.size()));
  EXPECT_EQ(pins.at("getattr").top[0].first, "a()");
  EXPECT_EQ(pins.at("create").served, kMoved);
  EXPECT_THAT(ComparePins(pins, measured), IsEmpty());
}

TEST(InstructionPinsTest, AFileWithABadLineIsRefused) {
  EXPECT_THAT(ParsePins("op/getattr many\n"),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

TEST(InstructionPinsTest, TheFunctionsKeptAreTheTwentyWithTheMost) {
  constexpr std::array<std::string_view, 1> kOrder = {"x"};
  absl::btree_map<std::string, uint64_t> self;
  for (uint64_t i = 1; i <= kManyFunctions; ++i) {
    self[absl::StrCat("f", i)] = i;
  }
  absl::btree_map<std::string, OperationProfile> measured;
  measured["x"] = Profile("x", kPinned, self);
  std::string text = RenderPins("", kOrder, {}, measured);
  ASSERT_OK_AND_ASSIGN(auto pins, ParsePins(text));
  ASSERT_THAT(pins.at("x").top, SizeIs(kPinnedFunctionCount));
  EXPECT_EQ(pins.at("x").top.front().first, "f30");
  EXPECT_EQ(pins.at("x").top.back().first, "f11");
}

// Two names that agree up to the cut are two rows, each with its own count.
TEST(InstructionPinsTest, ALongNameIsCutInItsRow) {
  constexpr std::array<std::string_view, 1> kOrder = {"x"};
  std::string whole(kPinnedNameBytes, 'w');
  std::string prefix(kPinnedNameBytes, 'v');
  absl::btree_map<std::string, OperationProfile> measured;
  measured["x"] = Profile("x", kPinned,
                          {{absl::StrCat(prefix, "::One"), kBusy},
                           {absl::StrCat(prefix, "::Two"), kQuiet},
                           {whole, kSmall}});
  std::string cut = absl::StrCat(prefix, "...");
  EXPECT_EQ(RenderPins("", kOrder, {}, measured),
            absl::StrCat("op/x ", kPinned, "\n",             //
                         "fn/x\t", kBusy, "\t", cut, "\n",   //
                         "fn/x\t", kQuiet, "\t", cut, "\n",  //
                         "fn/x\t", kSmall, "\t", whole, "\n"));
}

// A report compares such rows one by one, the most instructions first: here
// the first moved, and the second did not.
TEST(InstructionPinsTest, RowsOfOneCutNameAreComparedEachWithItsOwn) {
  std::string prefix(kPinnedNameBytes, 'v');
  std::string cut = absl::StrCat(prefix, "...");
  absl::btree_map<std::string, Pin> pins;
  pins["x"] = Pin{.served = kPinned, .top = {{cut, kMoved}, {cut, kQuiet}}};
  absl::btree_map<std::string, OperationProfile> measured;
  measured["x"] = Profile("x", kPastTheLimitAbove,
                          {{absl::StrCat(prefix, "::One"), kMovedTo},
                           {absl::StrCat(prefix, "::Two"), kQuiet}});
  std::vector<std::string> failures = ComparePins(pins, measured);
  ASSERT_THAT(failures, SizeIs(1));
  EXPECT_THAT(failures[0], EndsWith(absl::StrCat("\n    +", kBusy, "  ", cut)));
  EXPECT_EQ(absl::c_count(failures[0], '\n'), 1) << failures[0];
}

TEST(InstructionPinsTest, WithinOnePercentHoldsEitherWay) {
  absl::btree_map<std::string, Pin> pins{{"getattr", Pin{.served = kPinned}}};
  absl::btree_map<std::string, OperationProfile> measured;
  measured["getattr"] = Profile("getattr", kAtTheLimitAbove, {});
  EXPECT_THAT(ComparePins(pins, measured), IsEmpty());
  measured["getattr"] = Profile("getattr", kAtTheLimitBelow, {});
  EXPECT_THAT(ComparePins(pins, measured), IsEmpty());
}

TEST(InstructionPinsTest,
     AboveOnePercentFailsNamingTheOperationAndTheFunctionThatMoved) {
  absl::btree_map<std::string, Pin> pins;
  pins["getattr"] =
      Pin{.served = kPinned, .top = {{"walk()", kMoved}, {"x()", kSmall}}};
  pins["create"] = Pin{.served = kPinned, .top = {}};
  absl::btree_map<std::string, OperationProfile> measured;
  measured["getattr"] = Profile("getattr", kPastTheLimitAbove,
                                {{"walk()", kMovedTo}, {"x()", kSmall}});
  measured["create"] = Profile("create", kPinned, {});
  std::vector<std::string> failures = ComparePins(pins, measured);
  ASSERT_THAT(failures, SizeIs(1));
  EXPECT_THAT(failures[0],
              HasSubstr(absl::StrCat("getattr: ", kPastTheLimitAbove)));
  EXPECT_THAT(failures[0], HasSubstr("above"));
  EXPECT_THAT(failures[0],
              HasSubstr("a change that clearly simplifies the code may cost "
                        "up to 2% more per operation"));
  EXPECT_THAT(failures[0], HasSubstr(absl::StrCat("+", kBusy, "  walk()")));
  EXPECT_FALSE(absl::StrContains(failures[0], "x()"));
}

// The pins of a getattr of kPinned instructions beside the exempt ones: twice
// as many, so that 1% of them would show.
absl::StatusOr<absl::btree_map<std::string, Pin>> PinsWithExemptions() {
  return ParsePins(absl::StrCat(
      "op/getattr ", kPinned, "\npass/getattr/no-frame ", kPinned,
      " | general: dcfs/a.cc Getattr\npass/getattr/no-nested-frame ", kPinned,
      " | russ 2027-01-01: dcfs/b.h Read: a second place\n"));
}
constexpr uint64_t kExempt = 2 * kPinned;

// No proof: none was tried, because the verdict is a text, built from maps of
// strings, and the pins come from ParsePins, which reads text with RE2.
TEST(InstructionPinsTest, WhatAFuturePassTakesAwayIsBesideThePin) {
  ASSERT_OK_AND_ASSIGN(auto pins, PinsWithExemptions());
  absl::btree_map<std::string, OperationProfile> measured;
  for (uint64_t holds : {kAtTheLimitAbove, kAtTheLimitBelow}) {
    measured["getattr"] = Profile("getattr", kExempt + holds, {});
    EXPECT_THAT(ComparePins(pins, measured), IsEmpty()) << holds;
  }
  for (uint64_t moved : {kPastTheLimitAbove, kPastTheLimitBelow}) {
    measured["getattr"] = Profile("getattr", kExempt + moved, {});
    std::vector<std::string> failures = ComparePins(pins, measured);
    ASSERT_THAT(failures, SizeIs(1)) << moved;
    EXPECT_THAT(failures[0], HasSubstr(absl::StrCat(
                                 "getattr: ", kExempt + moved,
                                 " instructions against the pin of ", kPinned,
                                 " and ", kExempt, " for future LLVM passes")));
  }
  // The passes came, and their rows did not go.
  measured["getattr"] = Profile("getattr", kPinned, {});
  EXPECT_THAT(ComparePins(pins, measured),
              ElementsAre(HasSubstr("take out the pass/ row")));
}

// No proof: none was tried, because the file is a text, built from maps of
// strings.
TEST(InstructionPinsTest, ARewriteKeepsTheExemptionsBesideThePins) {
  constexpr std::array<std::string_view, 1> kOrder = {"getattr"};
  ASSERT_OK_AND_ASSIGN(auto pins, PinsWithExemptions());
  absl::btree_map<std::string, OperationProfile> measured;
  measured["getattr"] = Profile("getattr", kExempt + kMoved, {});
  EXPECT_EQ(
      RenderPins("", kOrder, pins, measured),
      absl::StrCat("op/getattr ", kMoved, "\npass/getattr/no-frame ", kPinned,
                   " | general: dcfs/a.cc Getattr\n",
                   "pass/getattr/no-nested-frame ", kPinned,
                   " | russ 2027-01-01: dcfs/b.h Read: a second place\n"));
  // Fewer than are exempt: nothing is left for the pin.
  measured["getattr"] = Profile("getattr", kMoved, {});
  EXPECT_THAT(RenderPins("", kOrder, pins, measured),
              StartsWith("op/getattr 0\n"));
}

// No proof: none was tried, because ParsePins reads text with RE2 into maps of
// strings.
TEST(InstructionPinsTest, AnExemptionNamesItsOperationItsPassAndItsPlace) {
  for (std::string_view row :
       {"pass/getattr 5 | general: dcfs/a.cc",
        "pass/getattr/ 5 | general: dcfs/a.cc",
        "pass//no-frame 5 | general: dcfs/a.cc", "pass/getattr/no-frame 5",
        "pass/getattr/no-frame 5 | general: ",
        "pass/getattr/no-frame 5 | dcfs/a.cc",
        "pass/getattr/no-frame 5 | not general: dcfs/a.cc",
        "pass/getattr/no-frame 5 | russ: dcfs/a.cc",
        "pass/getattr/no-frame many | general: dcfs/a.cc",
        "pass/getattr/no-frame | general: dcfs/a.cc",
        "pass/create/no-frame 5 | general: a.cc",
        "pass/getattr/x 5 | general: a\npass/getattr/x 5 | general: b"}) {
    EXPECT_THAT(ParsePins(absl::StrCat("op/getattr 10\n", row, "\n")),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << row;
  }
}

TEST(InstructionPinsTest, BelowOnePercentFailsAskingForALowerPin) {
  absl::btree_map<std::string, Pin> pins{{"unlink", Pin{.served = kPinned}}};
  absl::btree_map<std::string, OperationProfile> measured;
  measured["unlink"] = Profile("unlink", kPastTheLimitBelow, {});
  std::vector<std::string> failures = ComparePins(pins, measured);
  ASSERT_THAT(failures, SizeIs(1));
  EXPECT_THAT(failures[0], HasSubstr("below: lower the pin"));
  EXPECT_THAT(failures[0], HasSubstr("-1.01%"));
}

TEST(InstructionPinsTest, AnOperationWithNoPinOrNoMeasurementFails) {
  absl::btree_map<std::string, Pin> pins{{"old", Pin{.served = kSmall}}};
  absl::btree_map<std::string, OperationProfile> measured;
  measured["new"] = Profile("new", kBusy, {});
  std::vector<std::string> failures = ComparePins(pins, measured);
  ASSERT_THAT(failures, SizeIs(2));
  EXPECT_THAT(failures[0],
              HasSubstr(absl::StrCat("new: measured ", kBusy,
                                     " instructions and has no pin")));
  EXPECT_THAT(failures[1],
              HasSubstr(absl::StrCat("old: pinned at ", kSmall,
                                     " instructions and not measured")));
}

}  // namespace
}  // namespace dcfs
