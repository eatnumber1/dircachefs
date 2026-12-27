// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of the pure parts of the history gate (tools/history_gate.h):
// RemoteFailureKinds, which names why a Bazel run ended with exit 34, from the
// lines Bazel printed on 2026-12-16, and FirstErrors, which quotes the errors
// of a failed analysis of the tree under coverage.
#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/history_gate.h"
#include "tools/test_environment.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr std::string_view kRefused =
    "ERROR: /w/tools/BUILD.bazel:1:8: Testing //tools:%s failed: Remote "
    "Execution Failure:\n"
    "rpc error: code = Unauthenticated desc = UNAUTHENTICATED: User not "
    "found: incorrect key signing method: HS256\n";
constexpr std::string_view kLost =
    "ERROR: /w/tools/BUILD.bazel:1:8: Testing //tools:%s failed: Remote "
    "Execution Failure:\n"
    "receive execution update: rpc error: code = Unavailable desc = create "
    "pubsub channel for execution updates: ERR max number of clients "
    "reached\n";
constexpr std::string_view kOther =
    "ERROR: /w/tools/BUILD.bazel:1:8: Testing //tools:%s failed: Remote "
    "Execution Failure:\n"
    "the worker died\n";

std::string Block(std::string_view shape, std::string_view name) {
  return absl::StrReplaceAll(shape, {{"%s", name}});
}

TEST(RemoteFailureKinds, TheRefusedCredentialIsCountedWithItsFirstThreeLabels) {
  std::string output = "INFO: Streaming build results to: https://bb/inv/1\n";
  for (std::string_view name :
       {"a_test", "b_test", "c_test", "d_test", "e_test"}) {
    output += Block(kRefused, name);
  }
  std::string kinds = RemoteFailureKinds(output);
  EXPECT_THAT(kinds, HasSubstr("refused 5 actions as UNAUTHENTICATED"));
  EXPECT_THAT(kinds, HasSubstr("e.g. //tools:a_test, //tools:b_test, "
                               "//tools:c_test;"));
  EXPECT_THAT(kinds, Not(HasSubstr("d_test")));
  EXPECT_THAT(kinds, HasSubstr("nothing to rerun until it accepts again"));
}

TEST(RemoteFailureKinds, ALostUpdateStreamSaysARerunReadsTheCache) {
  std::string output = Block(kLost, "a_test") + Block(kLost, "b_test") +
                       "ERROR: Build did NOT complete successfully\n";
  EXPECT_THAT(RemoteFailureKinds(output),
              HasSubstr("lost 2 execution-update streams; a rerun reads any "
                        "that finished from the cache and runs the rest"));
}

// Each text a lost stream is told by, from Bazel's output of 2026-12-16.
TEST(RemoteFailureKinds, EachFormOfALostStreamIsOne) {
  EXPECT_THAT(
      RemoteFailureKinds(
          "ERROR: /x/test/qemu/BUILD.bazel:3701:11: Testing "
          "//test/qemu:sibylfs_full_10_test failed: (Exit 34): Remote "
          "Execution Failure:\nNot Found: receive execution update: rpc "
          "error: code = Unavailable desc = PubSub channel "
          "\"monitoredPubSub/taskStatusStream/{/uploads/u/blobs/b/225}\" "
          "does not start with verification message\n"),
      HasSubstr("lost 1 execution-update stream; a rerun reads any that "
                "finished from the cache and runs the rest "
                "(e.g. //test/qemu:sibylfs_full_10_test)"));
  EXPECT_THAT(
      RemoteFailureKinds(
          "ERROR: /x/test/qemu/BUILD.bazel:2683:19: Testing "
          "//test/qemu:kernel_facts_clone_test_xfs failed: (Exit 34): "
          "UNAVAILABLE: create pubsub channel for execution updates: ERR "
          "max number of clients reached\n"),
      HasSubstr("(e.g. //test/qemu:kernel_facts_clone_test_xfs)"));
  EXPECT_THAT(
      RemoteFailureKinds(
          "ERROR: /x/test/qemu/BUILD.bazel:9:1: Testing //test/qemu:t failed: "
          "(Exit 34): Remote Execution Failure:\nreceive execution update: "
          "unable to check existence of PubSub channel after 6 attempts\n"),
      HasSubstr("lost 1 execution-update stream; a rerun reads any that "
                "finished from the cache and runs the rest "
                "(e.g. //test/qemu:t)"));
}

// A block with a refusal and a lost-stream text is the refusal.
TEST(RemoteFailureKinds, ARefusalOutranksALostStreamInOneBlock) {
  std::string kinds = RemoteFailureKinds(
      "ERROR: /x/BUILD:1:1: Testing //x:y failed: (Exit 34): Remote "
      "Execution Failure:\nreceive execution update: UNAUTHENTICATED: User "
      "not found\n");
  EXPECT_THAT(kinds, HasSubstr("refused 1 action as UNAUTHENTICATED"));
  EXPECT_THAT(kinds, Not(HasSubstr("lost")));
}

// A failed action whose text names none of the kinds is still a remote
// failure, when it is an exit 34.
TEST(RemoteFailureKinds, AnExit34WithAnyTextIsAnotherRemoteFailure) {
  EXPECT_THAT(RemoteFailureKinds(
                  "ERROR: /x/BUILD:1:1: Testing //x:y failed: (Exit 34): "
                  "io.grpc.StatusRuntimeException: UNAVAILABLE: io "
                  "exception\n"),
              HasSubstr("1 remote execution failure, e.g. //x:y"));
  EXPECT_EQ(RemoteFailureKinds("ERROR: /x/BUILD:1:1: Compiling x.cc failed: "
                               "(Exit 1): UNAVAILABLE\n"),
            "");
}

// A label ends at the first character a label has no; one holds . + _ - and :.
TEST(RemoteFailureKinds, ALabelEndsAtTheFirstCharacterItCannotHave) {
  EXPECT_THAT(RemoteFailureKinds("ERROR: /x/BUILD:1:1: Testing //x:a.b+c_d-e, "
                                 "failed: UNAUTHENTICATED\n"),
              HasSubstr("e.g. //x:a.b+c_d-e;"));
  EXPECT_THAT(RemoteFailureKinds("ERROR: /x/BUILD:1:1: Action failed (from "
                                 "cc_library rule target //x:y) UNAUTHENTICATED"
                                 "\n"),
              HasSubstr("e.g. //x:y;"));
}

// A block with no label counts, and names none; only the first three labels
// of a kind are named.
TEST(RemoteFailureKinds, ABlockWithNoLabelCountsAndNamesNone) {
  std::string output = "ERROR: /x/BUILD:1:1: Action failed: UNAUTHENTICATED\n";
  for (std::string_view name : {"a", "b", "c", "d"}) {
    output += Block(kRefused, name);
  }
  std::string kinds = RemoteFailureKinds(output);
  EXPECT_THAT(kinds, HasSubstr("refused 5 actions as UNAUTHENTICATED, e.g. "
                               "//tools:a, //tools:b, //tools:c;"));
  EXPECT_THAT(kinds, Not(HasSubstr("//tools:d")));
}

// A kind whose blocks have no label is described by its count alone.
TEST(RemoteFailureKinds, AKindWithNoLabelsIsDescribedByItsCountAlone) {
  EXPECT_EQ(RemoteFailureKinds("ERROR: /x/BUILD:1:1: Action failed: "
                               "UNAUTHENTICATED\n"
                               "ERROR: /x/BUILD:2:1: Action failed: (Exit 34)\n"
                               "ERROR: /x/BUILD:3:1: Action failed: receive "
                               "execution update\n"),
            "the remote service refused 1 action as UNAUTHENTICATED; nothing "
            "to rerun until it accepts again; lost 1 execution-update "
            "stream; a rerun reads any that finished from the cache and runs "
            "the rest; 1 remote execution failure");
}

// Each line of Bazel's own ends the block: a refusal printed after it is not
// the action's.
TEST(RemoteFailureKinds, EachFormOfALineOfBazelsOwnEndsTheBlock) {
  for (std::string_view closing :
       {"INFO: 3 processes: 1 remote.", "WARNING: a warning",
        "//x:y   FAILED in 1.0s", "Executed 1 out of 1 test: 1 fails."}) {
    std::string output =
        absl::StrCat("ERROR: /x/BUILD:1:1: Testing //x:y failed: (Exit 34)\n",
                     closing, "\nUNAUTHENTICATED: User not found\n");
    EXPECT_THAT(RemoteFailureKinds(output),
                HasSubstr("1 remote execution failure, e.g. //x:y"))
        << closing;
    EXPECT_THAT(RemoteFailureKinds(output), Not(HasSubstr("refused")))
        << closing;
  }
}

// A line of Bazel's own ends the block: the text after the summary is not the
// failed action's.
TEST(RemoteFailureKinds, ALineOfBazelsOwnEndsTheBlock) {
  std::string kinds = RemoteFailureKinds(
      "ERROR: /x/tools/BUILD.bazel:257:8: Testing //tools:format_test failed: "
      "(Exit 34): io.grpc.StatusRuntimeException: UNAUTHENTICATED: User not "
      "found: incorrect key signing method: HS256\n"
      "INFO: 3 processes: 8 action cache hit, 2 internal, 1 remote.\n"
      "ERROR: Build did NOT complete successfully\n"
      "//tools:format_test   FAILED in 1.0s\n"
      "FAILED: \n"
      ": UNAUTHENTICATED: User not found: incorrect key signing method: "
      "HS256\n");
  EXPECT_THAT(kinds, HasSubstr("refused 1 action as"));
}

TEST(RemoteFailureKinds, AnyOtherRemoteExecutionFailureIsNamed) {
  EXPECT_THAT(RemoteFailureKinds(Block(kOther, "a_test")),
              HasSubstr("1 remote execution failure, e.g. //tools:a_test"));
  // The mnemonic's own words ("Remote Execution Failure") do not make a lost
  // stream or a refusal of an action that has neither.
  EXPECT_THAT(RemoteFailureKinds(Block(kOther, "a_test")),
              Not(HasSubstr("lost")));
}

TEST(RemoteFailureKinds, MixedKindsAreListedTogether) {
  std::string output = Block(kRefused, "a_test") + Block(kLost, "b_test") +
                       Block(kOther, "c_test");
  std::string kinds = RemoteFailureKinds(output);
  EXPECT_THAT(kinds, HasSubstr("refused 1 action as UNAUTHENTICATED, e.g. "
                               "//tools:a_test"));
  EXPECT_THAT(kinds, HasSubstr("lost 1 execution-update stream"));
  EXPECT_THAT(kinds, HasSubstr("1 remote execution failure, e.g. "
                               "//tools:c_test"));
}

TEST(RemoteFailureKinds, OutputWithNoSuchFailureIsEmpty) {
  EXPECT_EQ(RemoteFailureKinds(""), "");
  EXPECT_EQ(RemoteFailureKinds("ERROR: /w/BUILD:1:1: Compiling x.cc failed: "
                               "(Exit 1)\n//x:y FAILED in 1.0s\n"),
            "");
}

TEST(RemoteFailureKinds, NoCredentialOrHeaderValueIsPrinted) {
  std::string output =
      "ERROR: /w/BUILD:1:1: Testing //x:y failed: Remote Execution Failure:\n"
      "UNAUTHENTICATED: x-buildbuddy-api-key: SECRETKEY123 rejected\n"
      "ERROR: /w/BUILD:2:1: Testing //x:z failed: UNAUTHENTICATED "
      "--remote_header=x-buildbuddy-api-key=SECRETKEY456\n";
  std::string kinds = RemoteFailureKinds(output);
  EXPECT_THAT(kinds, HasSubstr("refused 2 actions"));
  EXPECT_THAT(kinds, Not(HasSubstr("SECRET")));
  EXPECT_THAT(kinds, Not(HasSubstr("buildbuddy")));
}

TEST(FirstErrors, EachErrorComesWithItsMessageAfterTheStack) {
  std::string output =
      "INFO: x\n"
      "ERROR: /w/a/BUILD:1:1: in rule //a:t: \n"
      "Traceback (most recent call last):\n"
      "\tFile \"/w/a.bzl\", line 5, in impl\n"
      "\t\tcall()\n"
      "  an indented frame\n"
      "Error in call: it broke\n"
      "ERROR: /w/b/BUILD:2:1: Analysis of target '//b:t' failed\n"
      "ERROR: /w/c/BUILD:3:1: second\n"
      "next line\n"
      "ERROR: /w/d/BUILD:4:1: fourth\n"
      "ERROR: Build did NOT complete successfully\n"
      "ERROR: Couldn't start the build. Unable to run tests\n";
  EXPECT_THAT(FirstErrors(output, 3),
              ::testing::ElementsAre(
                  "/w/a/BUILD:1:1: in rule //a:t: Error in call: it broke",
                  "/w/b/BUILD:2:1: Analysis of target '//b:t' failed",
                  "/w/c/BUILD:3:1: second next line"));
}

TEST(FirstErrors, BazelsOwnClosingLinesAreNoError) {
  EXPECT_THAT(FirstErrors("ERROR: Build did NOT complete successfully\n"
                          "ERROR: Couldn't start the build. Unable to run "
                          "tests\n",
                          3),
              ::testing::IsEmpty());
  EXPECT_THAT(FirstErrors("", 3), ::testing::IsEmpty());
}

TEST(FirstErrors, AnErrorWhoseStackEndsTheOutputHasNoMessage) {
  EXPECT_THAT(FirstErrors("ERROR: /w/BUILD:1:1: in rule //a:t:\n"
                          "Traceback (most recent call last):\n"
                          "\tFile \"/w/a.bzl\", line 5\n",
                          3),
              ::testing::ElementsAre("/w/BUILD:1:1: in rule //a:t:"));
}

// What Bazel 9.2.0 wrote on 2026-12-19 for `bazel test --nobuild
// --build_event_json_file=F` over this tree's test roots and `//...`, cut to
// the events of four targets (a test, a test it skipped as incompatible, that
// test's binary, and a library) and to the fields read here: so that the
// reader is tried on what Bazel writes, not only on the fake's.
std::string RealEvents(std::string_view variable = "RUN_SET_EVENTS") {
  absl::StatusOr<std::string> text =
      ReadFileToString(RequiredVariable(variable));
  EXPECT_TRUE(text.ok()) << text.status();
  return text.ok() ? *text : "";
}

std::string Event(std::string_view body) { return absl::StrCat(body, "\n"); }

constexpr std::string_view kFinished =
    R"({"id":{"buildFinished":{}},"finished":{"exitCode":{"code":1}}})";

// The event that Bazel marks as the last of its stream.
constexpr std::string_view kLast =
    R"({"id":{"buildMetrics":{}},"lastMessage":true})";

// The end of a whole stream of events: the build finished, and the last
// message.
std::string Finished() { return absl::StrCat(Event(kFinished), Event(kLast)); }

std::string Configured(std::string_view label) {
  return Event(absl::StrCat(R"({"id":{"targetConfigured":{"label":")", label,
                            R"("}},"configured":{"testSize":"SMALL"}})"));
}

TEST(TestsInEvents, ListsTheTestsOfRealEventsLessTheSkippedOnes) {
  absl::StatusOr<absl::btree_set<std::string>> tests =
      TestsInEvents(RealEvents());
  ASSERT_TRUE(tests.ok()) << tests.status();
  EXPECT_THAT(*tests, ::testing::ElementsAre("//dcfs:fuse_ops_test"));
}

// What Bazel 9.2.0 wrote on 2026-12-19 for the form the gate really runs:
// `bazel coverage --config=remote --keep_going --config=presubmit
// --combined_report=lcov --skip_incompatible_explicit_targets --nobuild
// --build_event_json_file=F -- LABELS`, with explicit labels (two tests and
// //dcfs:asan_runtime_test, which is incompatible under coverage), cut to
// the fields read here. A skipped explicit label is reported as a wildcard's
// is (targetCompleted aborted SKIPPED), and the stream ends with the event
// marked lastMessage.
TEST(TestsInEvents, ReadsTheEventsOfExplicitLabelsUnderCoverage) {
  absl::StatusOr<absl::btree_set<std::string>> tests =
      TestsInEvents(RealEvents("RUN_SET_EVENTS_EXPLICIT"));
  ASSERT_TRUE(tests.ok()) << tests.status();
  EXPECT_THAT(*tests,
              ::testing::ElementsAre("//test/qemu:cancel_inventory_test_uml",
                                     "//test/qemu:cancel_test_uml"));
}

// A stream with no event marked lastMessage was cut short, though it holds a
// buildFinished: it is no listing.
TEST(TestsInEvents, EventsWithNoLastMessageAreNoListing) {
  std::string whole = RealEvents("RUN_SET_EVENTS_EXPLICIT");
  size_t last = whole.rfind(kLast);
  ASSERT_NE(last, std::string::npos);
  EXPECT_TRUE(TestsInEvents(whole).ok());
  EXPECT_FALSE(TestsInEvents(whole.substr(0, last)).ok());
  EXPECT_FALSE(
      TestsInEvents(absl::StrCat(Configured("//a:t"), Event(kFinished))).ok());
  // An event that says lastMessage is false is not the last, nor is one
  // whose lastMessage is no boolean.
  for (std::string_view value : {"false", R"("yes")"}) {
    EXPECT_FALSE(
        TestsInEvents(
            absl::StrCat(Configured("//a:t"), Event(kFinished),
                         Event(absl::StrCat(R"({"id":{"buildMetrics":{}},)",
                                            R"("lastMessage":)", value, "}"))))
            .ok())
        << value;
  }
}

TEST(TestsInEvents, ATargetWithNoTestSizeIsNoTest) {
  absl::StatusOr<absl::btree_set<std::string>> tests = TestsInEvents(
      absl::StrCat(Configured("//a:t"),
                   Event(R"({"id":{"targetConfigured":{"label":"//a:lib"}},)"
                         R"("configured":{"targetKind":"cc_library rule"}})"),
                   Finished()));
  ASSERT_TRUE(tests.ok()) << tests.status();
  EXPECT_THAT(*tests, ::testing::ElementsAre("//a:t"));
}

TEST(TestsInEvents, ASkippedTestIsNotListedAndOneAbortedForAnotherReasonIs) {
  absl::StatusOr<absl::btree_set<std::string>> tests =
      TestsInEvents(absl::StrCat(
          Configured("//a:skipped"), Configured("//a:no_build"),
          Event(R"({"id":{"targetCompleted":{"label":"//a:skipped"}},)"
                R"("aborted":{"reason":"SKIPPED"}})"),
          Event(R"({"id":{"targetCompleted":{"label":"//a:no_build"}},)"
                R"("aborted":{"reason":"NO_BUILD"}})"),
          Finished()));
  ASSERT_TRUE(tests.ok()) << tests.status();
  EXPECT_THAT(*tests, ::testing::ElementsAre("//a:no_build"));
}

// Tests configured and all skipped (incompatible with the build) are an
// answer, an empty set, not an error: a set of such tests has none to run.
TEST(TestsInEvents, TestsThatAreAllSkippedAreAnEmptySet) {
  absl::StatusOr<absl::btree_set<std::string>> tests = TestsInEvents(
      absl::StrCat(Configured("//a:skipped"),
                   Event(R"({"id":{"targetCompleted":{"label":"//a:skipped"}},)"
                         R"("aborted":{"reason":"SKIPPED"}})"),
                   Finished()));
  ASSERT_TRUE(tests.ok()) << tests.status();
  EXPECT_THAT(*tests, ::testing::IsEmpty());
}

// Events that lack the fields read are no test and no skip, whatever else
// they say.
TEST(TestsInEvents, EventsWithoutTheFieldsReadAreIgnored) {
  absl::StatusOr<absl::btree_set<std::string>> tests = TestsInEvents(
      absl::StrCat(Configured("//a:t"),
                   Event(R"({"id":{"targetConfigured":{"label":"//a:x"}}})"),
                   Event(R"({"id":{"targetCompleted":{"label":"//a:t"}}})"),
                   Event(R"({"id":{"targetCompleted":{"label":"//a:t"}},)"
                         R"("aborted":{"description":"no reason"}})"),
                   Finished()));
  ASSERT_TRUE(tests.ok()) << tests.status();
  EXPECT_THAT(*tests, ::testing::ElementsAre("//a:t"));
  // An event whose id is an empty object is no event.
  EXPECT_FALSE(TestsInEvents(absl::StrCat(Configured("//a:t"),
                                          Event(R"({"id":{}})"), Finished()))
                   .ok());
}

TEST(TestsInEvents, EventsThatCannotBeReadAreAnError) {
  EXPECT_FALSE(
      TestsInEvents(absl::StrCat(Configured("//a:t"), "not json\n", Finished()))
          .ok());
  // Cut short: no buildFinished.
  EXPECT_FALSE(TestsInEvents(Configured("//a:t")).ok());
  // No test at all.
  EXPECT_FALSE(TestsInEvents(Finished()).ok());
  EXPECT_FALSE(TestsInEvents("").ok());
  // A line that is JSON but no object, and an event with no id.
  EXPECT_FALSE(
      TestsInEvents(absl::StrCat(Configured("//a:t"), "[1]\n", Finished()))
          .ok());
  EXPECT_FALSE(
      TestsInEvents(absl::StrCat(Configured("//a:t"), "{}\n", Finished()))
          .ok());
}

// The events of a canonical command line holding `options` (`name=value`).
std::string CommandLine(const std::vector<std::string> &options) {
  std::vector<std::string> listed;
  for (const std::string &option : options) {
    size_t equals = option.find('=');
    listed.push_back(absl::StrCat(
        R"({"optionName":")", option.substr(0, equals), R"(","optionValue":")",
        option.substr(equals + 1), R"("})"));
  }
  return Event(absl::StrCat(
      R"({"id":{"structuredCommandLine":{"commandLineLabel":"canonical"}},)",
      R"("structuredCommandLine":{"commandLineLabel":"canonical","sections":)",
      R"([{"sectionLabel":"command options","optionList":{"option":[)",
      absl::StrJoin(listed, ","), R"(]}}]}})"));
}

// A configured test of `size` with `tags`.
std::string TestOf(std::string_view label, std::string_view size,
                   std::string_view tags = "") {
  return Event(absl::StrCat(
      R"({"id":{"targetConfigured":{"label":")", label,
      R"("}},"configured":{"targetKind":"cc_test rule","testSize":")", size,
      R"(")", tags.empty() ? "" : absl::StrCat(R"(,"tag":[)", tags, "]"),
      "}}"));
}

// What the tests are left by `options`: three tests of different sizes and
// tags.
absl::StatusOr<absl::btree_set<std::string>> RunUnder(
    const std::vector<std::string> &options) {
  return TestsRunInEvents(
      absl::StrCat(CommandLine(options), TestOf("//a:s", "SMALL", R"("fast")"),
                   TestOf("//a:m", "MEDIUM", R"("slow","uml")"),
                   TestOf("//a:l", "LARGE"), Finished()));
}

TEST(TestsRunInEvents, LeavesOutWhatTheFiltersOfRealEventsLeaveOut) {
  // Captured with `--test_tag_filters=-pynfs,-no-remote-exec
  // --test_size_filters=small,medium`: the tag filter takes out the pynfs
  // test, which Bazel still configures and does not skip.
  absl::StatusOr<absl::btree_set<std::string>> tests =
      TestsRunInEvents(RealEvents("RUN_SET_FILTER_EVENTS"));
  ASSERT_TRUE(tests.ok()) << tests.status();
  EXPECT_THAT(*tests, ::testing::ElementsAre("//tools:graph_diff_test",
                                             "//tools:history_gate_lib_test"));
  absl::StatusOr<absl::btree_set<std::string>> all =
      TestsInEvents(RealEvents("RUN_SET_FILTER_EVENTS"));
  ASSERT_TRUE(all.ok()) << all.status();
  EXPECT_THAT(*all, ::testing::SizeIs(3));
}

TEST(TestsRunInEvents, SizeFiltersTakeTheIncludedAndLeaveOutTheExcluded) {
  EXPECT_THAT(*RunUnder({}), ::testing::ElementsAre("//a:l", "//a:m", "//a:s"));
  EXPECT_THAT(*RunUnder({"test_size_filters=small"}),
              ::testing::ElementsAre("//a:s"));
  EXPECT_THAT(*RunUnder({"test_size_filters=small,medium"}),
              ::testing::ElementsAre("//a:m", "//a:s"));
  EXPECT_THAT(*RunUnder({"test_size_filters=-large"}),
              ::testing::ElementsAre("//a:m", "//a:s"));
}

// Bazel's TestSizeFilterConverter (EnumFilterConverter at 9.2.0,
// lib/packages): names match without regard to case, a list of only exclusions
// is every size but those, and a list that leaves no size, an unknown name
// or an empty entry is an error of the command, not a filter.
TEST(TestsRunInEvents, SizeFiltersAreBazelsEnumFilter) {
  EXPECT_THAT(*RunUnder({"test_size_filters=Small"}),
              ::testing::ElementsAre("//a:s"));
  EXPECT_THAT(*RunUnder({"test_size_filters=SMALL,Medium"}),
              ::testing::ElementsAre("//a:m", "//a:s"));
  EXPECT_THAT(*RunUnder({"test_size_filters=-SMALL,-medium"}),
              ::testing::ElementsAre("//a:l"));
  EXPECT_THAT(*RunUnder({"test_size_filters=small,medium,-medium"}),
              ::testing::ElementsAre("//a:s"));
  EXPECT_FALSE(RunUnder({"test_size_filters=small,-small"}).ok());
  EXPECT_FALSE(
      RunUnder({"test_size_filters=-small,-medium,-large,-enormous"}).ok());
  EXPECT_FALSE(RunUnder({"test_size_filters=tiny"}).ok());
  EXPECT_FALSE(RunUnder({"test_size_filters=small,"}).ok());
}

// Bazel's tagFilter (TargetUtils, with sortTagsBySense of TestTargetUtils, at
// 9.2.0, lib/packages): `-tag` is excluded, `+tag` and a bare `tag` are
// required (the `+` is syntax), `manual` bare is no filter, and a test with
// any required tag, if there are any, and none excluded passes.
TEST(TestsRunInEvents, TagFiltersAreBazelsTagFilter) {
  EXPECT_THAT(*RunUnder({"test_tag_filters=+fast"}),
              ::testing::ElementsAre("//a:s"));
  EXPECT_THAT(*RunUnder({"test_tag_filters=+fast,+uml"}),
              ::testing::ElementsAre("//a:m", "//a:s"));
  EXPECT_THAT(*RunUnder({"test_tag_filters=manual,-slow"}),
              ::testing::ElementsAre("//a:l", "//a:s"));
  EXPECT_THAT(*RunUnder({"test_tag_filters=manual"}),
              ::testing::ElementsAre("//a:l", "//a:m", "//a:s"));
  // Bazel's comma-separated list keeps the empty entries: `,-slow,` is
  // ["", "-slow", ""], and the empty tag is required, which no test has.
  EXPECT_THAT(*RunUnder({"test_tag_filters=,-slow,"}), ::testing::IsEmpty());
  EXPECT_THAT(*RunUnder({"test_tag_filters=-slow,"}), ::testing::IsEmpty());
  EXPECT_THAT(*RunUnder({"test_tag_filters="}),
              ::testing::ElementsAre("//a:l", "//a:m", "//a:s"));
  absl::StatusOr<absl::btree_set<std::string>> manual =
      TestsRunInEvents(absl::StrCat(CommandLine({"test_tag_filters=+manual"}),
                                    TestOf("//a:man", "SMALL", R"("manual")"),
                                    TestOf("//a:s", "SMALL"), Finished()));
  ASSERT_TRUE(manual.ok()) << manual.status();
  EXPECT_THAT(*manual, ::testing::ElementsAre("//a:man"));
  absl::StatusOr<absl::btree_set<std::string>> left_out =
      TestsRunInEvents(absl::StrCat(CommandLine({"test_tag_filters=-manual"}),
                                    TestOf("//a:man", "SMALL", R"("manual")"),
                                    TestOf("//a:s", "SMALL"), Finished()));
  ASSERT_TRUE(left_out.ok()) << left_out.status();
  EXPECT_THAT(*left_out, ::testing::ElementsAre("//a:s"));
}

TEST(TestsRunInEvents, TagFiltersNeedAnIncludedTagAndNoExcludedOne) {
  EXPECT_THAT(*RunUnder({"test_tag_filters=-slow"}),
              ::testing::ElementsAre("//a:l", "//a:s"));
  EXPECT_THAT(*RunUnder({"test_tag_filters=fast,uml"}),
              ::testing::ElementsAre("//a:m", "//a:s"));
  EXPECT_THAT(*RunUnder({"test_tag_filters=fast,uml,-slow"}),
              ::testing::ElementsAre("//a:s"));
  EXPECT_THAT(*RunUnder({"test_tag_filters=-slow", "test_size_filters=small"}),
              ::testing::ElementsAre("//a:s"));
}

// Bazel's tag filter reads Rule.getRuleTags, which for a test also holds the
// values of its size, timeout, flaky and local attributes; the events carry
// the tags alone, so a filter that names one of them is not judged.
TEST(TestsRunInEvents, ATagFilterNamingAnAttributeIsNotJudged) {
  for (std::string_view value :
       {"small", "medium", "large", "enormous", "short", "moderate", "long",
        "eternal", "flaky", "noflaky", "local", "nolocal"}) {
    for (std::string_view sign : {"", "+", "-"}) {
      absl::StatusOr<absl::btree_set<std::string>> run =
          RunUnder({absl::StrCat("test_tag_filters=slow,", sign, value)});
      ASSERT_FALSE(run.ok()) << sign << value;
      EXPECT_THAT(run.status().ToString(),
                  ::testing::HasSubstr(absl::StrCat(sign, value)));
    }
  }
  // A tag that only looks like one is a tag.
  EXPECT_TRUE(RunUnder({"test_tag_filters=-larger,+shorter,Large"}).ok());
}

TEST(TestsRunInEvents, TheLastOccurrenceOfAFilterIsTheOneInEffect) {
  EXPECT_THAT(*RunUnder({"test_size_filters=small", "test_size_filters=large"}),
              ::testing::ElementsAre("//a:l"));
  // An empty value is no filter.
  EXPECT_THAT(*RunUnder({"test_size_filters=small", "test_size_filters="}),
              ::testing::ElementsAre("//a:l", "//a:m", "//a:s"));
}

// An event that is not the stream's canonical command line, a command line
// with no sections, a section that holds no options, and a tag that is no
// string: each is read as what it is, without a filter.
TEST(TestsRunInEvents, ReadsOnlyTheCanonicalCommandLineAndWhatItHolds) {
  std::string other = Event(
      R"({"id":{"structuredCommandLine":{"commandLineLabel":"original"}},)"
      R"("structuredCommandLine":{"commandLineLabel":"original",)"
      R"("sections":[{"sectionLabel":"command options","optionList":)"
      R"({"option":[{"optionName":"test_size_filters",)"
      R"("optionValue":"large"}]}}]}})");
  std::string no_sections =
      Event(R"({"id":{"structuredCommandLine":{}},"structuredCommandLine":)"
            R"({"commandLineLabel":"tool"}})");
  std::string odd_sections =
      Event(R"({"id":{"structuredCommandLine":{}},"structuredCommandLine":)"
            R"({"commandLineLabel":"canonical","sections":[7,)"
            R"({"sectionLabel":"startup options"},{},)"
            R"({"sectionLabel":"command options"},)"
            R"({"sectionLabel":"command options","optionList":{"option":[5,)"
            R"({"optionValue":"4"},{"optionName":"jobs","optionValue":"4"},)"
            R"({"optionName":"test_size_filters"}]}}]}})");
  std::string odd_tags =
      Event(R"({"id":{"targetConfigured":{"label":"//a:odd"}},"configured":)"
            R"({"testSize":"SMALL","tag":["fast",3]}})");
  std::string no_list_of_sections =
      Event(R"({"id":{"structuredCommandLine":{}},"structuredCommandLine":)"
            R"({"commandLineLabel":"canonical"}})");
  std::string no_body =
      Event(R"({"id":{"structuredCommandLine":{}},"structuredCommandLine":3})");
  absl::StatusOr<absl::btree_set<std::string>> tests =
      TestsRunInEvents(absl::StrCat(
          other, no_sections, no_body, no_list_of_sections, odd_sections,
          TestOf("//a:s", "SMALL"), odd_tags, Finished()));
  ASSERT_TRUE(tests.ok()) << tests.status();
  EXPECT_THAT(*tests, ::testing::ElementsAre("//a:odd", "//a:s"));
  // Only a canonical line makes the filters known.
  EXPECT_FALSE(
      TestsRunInEvents(absl::StrCat(other, no_sections, no_body,
                                    TestOf("//a:s", "SMALL"), Finished()))
          .ok());
}

TEST(TestsRunInEvents, ASkippedTestIsLeftOutToo) {
  absl::StatusOr<absl::btree_set<std::string>> tests = TestsRunInEvents(
      absl::StrCat(CommandLine({}), TestOf("//a:s", "SMALL"),
                   TestOf("//a:never", "SMALL"),
                   Event(R"({"id":{"targetCompleted":{"label":"//a:never"}},)"
                         R"("aborted":{"reason":"SKIPPED"}})"),
                   Finished()));
  ASSERT_TRUE(tests.ok()) << tests.status();
  EXPECT_THAT(*tests, ::testing::ElementsAre("//a:s"));
}

TEST(TestsRunInEvents, FiltersItCannotJudgeAndMissingOnesAreAnError) {
  EXPECT_FALSE(RunUnder({"test_lang_filters=cc"}).ok());
  EXPECT_FALSE(RunUnder({"test_timeout_filters=short"}).ok());
  // Both with an empty value are no filter.
  EXPECT_TRUE(RunUnder({"test_lang_filters=", "test_timeout_filters="}).ok());
  // No canonical command line: the filters are not known.
  EXPECT_FALSE(
      TestsRunInEvents(absl::StrCat(TestOf("//a:s", "SMALL"), Finished()))
          .ok());
  // Events that TestsInEvents refuses.
  EXPECT_FALSE(
      TestsRunInEvents(absl::StrCat(CommandLine({}), TestOf("//a:s", "SMALL")))
          .ok());
  EXPECT_FALSE(
      TestsRunInEvents(absl::StrCat(CommandLine({}), Finished())).ok());
}

TEST(LostTests, AreTheTestsOfBaseThatTipLacks) {
  EXPECT_THAT(LostTests({"//a:t", "//a:u", "//a:v"}, {"//a:u", "//a:w"}),
              ::testing::ElementsAre("//a:t", "//a:v"));
  EXPECT_THAT(LostTests({"//a:t"}, {"//a:t", "//a:new"}), ::testing::IsEmpty());
}

// The waivers of a test that stopped running (history_gate.h, WaiverProblem):
// the run set at TIP holds //x:t and //x:m, //x:old is a path that BASE had and
// TIP has not, and the commit is dated 2026-12-24.
WaiverFacts Facts() {
  return {
      .tip_run = {"//x:t", "//x:m"},
      .exists_at_base =
          [](std::string_view path) {
            return path == "old/subject.cc" || path == "old/own.cc" ||
                   path == "kept.cc";
          },
      .exists_at_tip = [](std::string_view path) { return path == "kept.cc"; },
      .own_sources = [](std::string_view label)
          -> absl::StatusOr<std::vector<std::string>> {
        if (label == "//a:broken") {
          return InternalErrorBuilder() << "bazel exit 7";
        }
        return std::vector<std::string>{"old/own.cc", "a/data.txt"};
      }};
}

constexpr std::string_view kDate = "2026-12-24";

// An entry of a commit dated kDate.
WeakensEntry Entry(std::string_view text) {
  return {.text = std::string(text), .date = std::string(kDate)};
}

// What an entry parses to; a failure of the test when it does not.
ParsedWeakens Parsed(std::string_view text) {
  std::optional<ParsedWeakens> parsed = ParseWeakensEntry(text);
  if (!parsed.has_value()) {
    ADD_FAILURE() << text << " does not parse";
    return {};
  }
  return *std::move(parsed);
}

std::string Problem(std::string_view reason, std::string_view label = "//a:t") {
  return WaiverProblem(reason, label, kDate, Facts());
}

TEST(ParseWeakensEntry, ReadsLabelsThenTheReasonAfterTheLastColon) {
  ParsedWeakens one = Parsed("//a:t: moved to //x:t, same cases");
  EXPECT_THAT(one.labels, ::testing::ElementsAre("//a:t"));
  EXPECT_EQ(one.reason, "moved to //x:t, same cases");
  // The labels as the lines of a wrapped entry join: commas, or only spaces.
  ParsedWeakens many = Parsed("//a:t, //b:u, //c:v: subsumed by //x:t");
  EXPECT_THAT(many.labels, ::testing::ElementsAre("//a:t", "//b:u", "//c:v"));
  EXPECT_EQ(many.reason, "subsumed by //x:t");
  ParsedWeakens spaced = Parsed("//a:t //b:u: why");
  EXPECT_THAT(spaced.labels, ::testing::ElementsAre("//a:t", "//b:u"));
}

TEST(ParseWeakensEntry, NothingForAnythingElse) {
  EXPECT_FALSE(ParseWeakensEntry("").has_value());
  EXPECT_FALSE(ParseWeakensEntry("none: docs").has_value());
  EXPECT_FALSE(ParseWeakensEntry("u runs as v now").has_value());
  // The old form: a label in the middle of prose.
  EXPECT_FALSE(ParseWeakensEntry("//a:u is gone").has_value());
  EXPECT_FALSE(ParseWeakensEntry("//a:u, //a:v is gone").has_value());
  // No reason after the colon, or no colon at all.
  EXPECT_FALSE(ParseWeakensEntry("//a:u:").has_value());
  EXPECT_FALSE(ParseWeakensEntry("//a:u,").has_value());
  // A bare name is no label; neither is a label with two colons or none.
  EXPECT_FALSE(ParseWeakensEntry("u: gone").has_value());
  EXPECT_FALSE(ParseWeakensEntry("//a:u:b: gone").has_value());
  EXPECT_FALSE(ParseWeakensEntry("//a: gone").has_value());
}

TEST(WaiverProblem, MovedAndSubsumedNeedATestInTheRunSetAtTip) {
  EXPECT_EQ(Problem("moved to //x:t"), "");
  EXPECT_EQ(Problem("subsumed by //x:t"), "");
  EXPECT_EQ(Problem("moved to //x:t, the same cases on ext4"), "");
  EXPECT_EQ(Problem("subsumed by //x:m, and more"), "");
  // In the tree, a manual test, or none at all: not in the run set.
  EXPECT_THAT(Problem("subsumed by //x:manual_one"),
              HasSubstr("//x:manual_one is not in the run set at TIP"));
  EXPECT_THAT(Problem("moved to //x:nowhere"),
              HasSubstr("//x:nowhere is not in the run set at TIP"));
  // The form: one label, then a comma and why, or nothing.
  EXPECT_THAT(Problem("moved to //x:t and more"), HasSubstr("takes one label"));
  EXPECT_THAT(Problem("moved to nfs_test"), HasSubstr("takes one label"));
  EXPECT_THAT(Problem("moved to "), HasSubstr("takes one label"));
  EXPECT_THAT(Problem("moved to //x:"), HasSubstr("takes one label"));
  EXPECT_THAT(Problem("moved to //x:t,y"), HasSubstr("takes one label"));
  EXPECT_THAT(Problem("moved to //x:t."), HasSubstr("not even a full stop"));
  EXPECT_THAT(Problem("Moved to //x:t"), HasSubstr("none of the three"));
}

TEST(WaiverProblem, ADeletedSubjectExistsAtBaseAndNotAtTip) {
  EXPECT_EQ(Problem("subject deleted: old/subject.cc"), "");
  EXPECT_EQ(Problem("subject deleted: old/subject.cc, it was the only user"),
            "");
  EXPECT_THAT(Problem("subject deleted: kept.cc"),
              HasSubstr("kept.cc still exists at TIP"));
  EXPECT_THAT(Problem("subject deleted: never/was.cc"),
              HasSubstr("never/was.cc does not exist at BASE"));
  EXPECT_THAT(Problem("subject deleted: "), HasSubstr("takes one path"));
  EXPECT_THAT(Problem("subject deleted: old/subject.cc."),
              HasSubstr("not even a full stop"));
  // The test is no subject: not a test file, nor a file the lost test names.
  for (std::string_view path : {"tools/foo_test.cc", "test/qemu/guest/x.sh",
                                "a/BUILD.bazel", "old/own.cc"}) {
    EXPECT_THAT(Problem(absl::StrCat("subject deleted: ", path)),
                HasSubstr("is the test, not what it tests"))
        << path;
  }
  EXPECT_THAT(Problem("subject deleted: old/subject.cc", "//a:broken"),
              HasSubstr("cannot read the files //a:broken names at BASE"));
  EXPECT_THAT(Problem("subject deleted: a.cc and b.cc"),
              HasSubstr("takes one path"));
}

TEST(WaiverProblem, RussCostsARealDateNotAfterTheCommitAndWords) {
  EXPECT_EQ(Problem("russ 2026-12-24: \"Yes please\""), "");
  EXPECT_EQ(Problem("russ 2026-12-20: \"Adopt as written\""), "");
  EXPECT_EQ(Problem("russ 2024-02-29: \"a leap day\""), "");
  EXPECT_THAT(Problem("russ 2026-12-25: \"Yes please\""),
              HasSubstr("is after the commit's, 2026-12-24"));
  EXPECT_THAT(Problem("russ 2999-01-01: \"Yes please\""),
              HasSubstr("is after the commit's"));
  EXPECT_THAT(Problem("russ 2026-12-24: \"\""), HasSubstr("words are empty"));
  EXPECT_THAT(Problem("russ 2026-12-24: \"  \""), HasSubstr("words are empty"));
  EXPECT_THAT(Problem("russ 2026-12-24: Yes please"),
              HasSubstr("double quotes"));
  EXPECT_THAT(Problem("russ 2026-12-24: \""), HasSubstr("double quotes"));
  EXPECT_THAT(Problem("russ 2026-12-24: \"Yes please"),
              HasSubstr("double quotes"));
  EXPECT_THAT(Problem("russ 2026-12-24:"), HasSubstr("real date"));
  // Not dates: a month 13, the 30th of February, a 29th without a leap year,
  // a day 0, short forms.
  for (std::string_view date :
       {"2026-13-01", "2026-02-30", "2025-02-29", "2026-12-00", "2026-1-01",
        "26-12-24", "yesterday", "2026/12/24", "2026-12-2x"}) {
    EXPECT_THAT(Problem(absl::StrCat("russ ", date, ": \"words\"")),
                HasSubstr("real date"))
        << date;
  }
}

TEST(MisplacedWaiver, ALabelThatIsNotFirstWithAReasonOfAWaiver) {
  for (std::string_view text :
       {"tools/x_test.cc //a:u: moved to //a:v",
        "tools/x_test.cc //a:u: subsumed by //a:v, WHY",
        "test/BUILD.bazel //a:t, //a:u: subject deleted: a/u.cc",
        "x_test.cc: //a:u: russ 2026-12-24: \"Yes please\""}) {
    EXPECT_TRUE(MisplacedWaiver(text)) << text;
  }
}

// A label first is JudgeLostTest's to judge, and any other prose with a label
// is a reason for weakens_tool, which names a file and waives no lost test.
TEST(MisplacedWaiver, NoOtherEntryIsOne) {
  for (std::string_view text :
       {"//a:u: moved to //a:v", "//a:t, //a:u: subsumed by //a:v",
        "//a:u: no gate runs it any more", "tools/x_test.cc",
        "tools/BUILD.bazel //a:u: loses its external rows",
        "tools/x_test.cc X.Y: moved to //a:v",
        "tools/x_test.cc X.Y: its check moved to //a:v", "//a:u:", ""}) {
    EXPECT_FALSE(MisplacedWaiver(text)) << text;
  }
}

// The indices of the entries that UnusableWaivers names.
std::vector<size_t> Unusable(const std::vector<std::string_view> &texts) {
  std::vector<WeakensEntry> entries;
  entries.reserve(texts.size());
  for (std::string_view text : texts) entries.push_back(Entry(text));
  std::vector<size_t> found;
  for (const UnusableWaiver &unusable : UnusableWaivers(entries)) {
    EXPECT_FALSE(unusable.problem.empty());
    found.push_back(unusable.entry);
  }
  return found;
}

TEST(UnusableWaivers, AReasonInAWrongForm) {
  for (std::string_view text :
       {"//a:u: subsumed by //a:v.",
        "//a:u: subsumed by //a:v: it reads the lists itself",
        "//a:u: moved to //a:v and more",
        "//a:u: moved to //a:", "//a:u: subject deleted: tools/x.py.",
        "//a:u: subject deleted: a.cc and b.cc",
        "//a:u: subject deleted: test/qemu/guest/x.sh, whose log it read",
        "//a:u: subject deleted: formal/known_bugs/x.cfg",
        "//a:u: russ 2026-12-25: \"Yes please\"",
        "//a:u: russ 2026-12-24: Yes please", "//a:u: russ 2026-12-24: \"\""}) {
    EXPECT_THAT(Unusable({text}), ::testing::ElementsAre(0)) << text;
  }
}

// What needs the list of tests or the trees is the run set's to judge, and
// prose of a living test may begin with a waiver's words.
TEST(UnusableWaivers, NoOtherEntryIsOne) {
  for (std::string_view text :
       {"//a:u: moved to //a:v", "//a:u: subsumed by //a:nowhere, WHY.",
        "//a:u: subject deleted: never/was.cc",
        "//a:u: russ 2026-12-24: \"Yes please\"",
        "//a:u: no gate runs it any more", "//a:u: moved to a file of its own",
        "//a:u: russ asked for it", "none: docs", ""}) {
    EXPECT_THAT(Unusable({text}), ::testing::IsEmpty()) << text;
  }
}

TEST(UnusableWaivers, AnotherEntryOfASoundFormMakesUpForIt) {
  EXPECT_THAT(Unusable({"//a:u: moved to //a:v.", "//a:u: moved to //a:v"}),
              ::testing::IsEmpty());
  // An ordinary line about the test is no waiver of it.
  EXPECT_THAT(Unusable({"//a:u: one row fewer", "//a:u: moved to //a:v."}),
              ::testing::ElementsAre(1));
  // Of two labels, one is left without.
  EXPECT_THAT(
      Unusable({"//a:t, //a:u: moved to //a:v.", "//a:u: moved to //a:v"}),
      ::testing::ElementsAre(0));
}

TEST(WaiverProblem, AnythingElseIsNoneOfTheThree) {
  for (std::string_view reason :
       {"runs every night", "only a night runs it now", "it is gone",
        "manual: the nightly run has it", "", "russ said so"}) {
    EXPECT_FALSE(Problem(reason).empty()) << reason;
  }
  EXPECT_THAT(Problem("runs every night"), HasSubstr("none of the three"));
}

TEST(JudgeLostTest, AnEntryThatNamesTheLabelAndHoldsWaivesIt) {
  std::vector<WeakensEntry> entries = {Entry("none: docs"),
                                       Entry("//a:t: moved to //x:t")};
  WaiverJudgement judged = JudgeLostTest("//a:t", entries, Facts());
  EXPECT_EQ(judged.waived_by, 1u);
  EXPECT_THAT(judged.problems, ::testing::IsEmpty());
}

TEST(JudgeLostTest, ALabelAmongSeveralWithoutACoverIsRefusedAlone) {
  std::vector<WeakensEntry> entries = {
      Entry("//a:t, //a:u: subsumed by //x:t")};
  EXPECT_EQ(JudgeLostTest("//a:t", entries, Facts()).waived_by, 0u);
  EXPECT_EQ(JudgeLostTest("//a:u", entries, Facts()).waived_by, 0u);
  // The same line does not name //a:v: nothing to say of it.
  WaiverJudgement other = JudgeLostTest("//a:v", entries, Facts());
  EXPECT_EQ(other.waived_by, std::nullopt);
  EXPECT_THAT(other.problems, ::testing::IsEmpty());
}

TEST(JudgeLostTest, AnEntryThatNamesItWithoutAReasonThatHoldsSaysWhy) {
  std::vector<WeakensEntry> entries = {Entry("//a:t: runs every night"),
                                       Entry("//a:t: moved to //x:manual"),
                                       Entry("//a:t is gone")};
  WaiverJudgement judged = JudgeLostTest("//a:t", entries, Facts());
  EXPECT_EQ(judged.waived_by, std::nullopt);
  ASSERT_EQ(judged.problems.size(), 3u);
  EXPECT_THAT(judged.problems[0], HasSubstr("none of the three"));
  EXPECT_THAT(judged.problems[1], HasSubstr("//x:manual is not in the run"));
  EXPECT_THAT(judged.problems[2], HasSubstr("not `LABEL[, LABEL...]: REASON`"));
}

TEST(JudgeLostTest, AnEntryNamesWholeLabelsOnly) {
  std::vector<WeakensEntry> entries = {Entry("//a:u2: moved to //x:t"),
                                       Entry("//b:u: moved to //x:t")};
  WaiverJudgement judged = JudgeLostTest("//a:u", entries, Facts());
  EXPECT_EQ(judged.waived_by, std::nullopt);
  EXPECT_THAT(judged.problems, ::testing::IsEmpty());
}

TEST(FormatWaiverRefusal, ListsTheTestsThenWhyThenTheWayOut) {
  std::string plain = FormatWaiverRefusal({"//a:t"}, {});
  EXPECT_THAT(plain, testing::StartsWith(FormatLostTests({"//a:t"}) +
                                         "; fix: keep it running, or "));
  EXPECT_THAT(plain, Not(HasSubstr("why:")));
  std::string told = FormatWaiverRefusal({"//a:t"}, {"//a:t: no good"});
  EXPECT_THAT(told, HasSubstr("//a:t\nwhy:\n  //a:t: no good; fix:"));
  EXPECT_THAT(told, HasSubstr(WaiverGrammar()));
}

TEST(WaiverGrammar, SaysTheThreeFormsAndThatTheThirdMeansAskingRuss) {
  std::string grammar = WaiverGrammar();
  EXPECT_THAT(grammar, HasSubstr("moved to //x:t[, WHY]"));
  EXPECT_THAT(grammar, HasSubstr("subsumed by //x:t[, WHY]"));
  EXPECT_THAT(grammar, HasSubstr("subject deleted: PATH[, WHY]"));
  EXPECT_THAT(grammar, HasSubstr("russ YYYY-MM-DD: \"his words\""));
  EXPECT_THAT(grammar, HasSubstr("asking russ first, by way of Integration"));
}

constexpr double kMedianOfA = 4.0;
constexpr double kMedianOfB = 23.5;
constexpr double kQuickSeconds = 3;
constexpr double kMiddleSeconds = 30;
constexpr double kOwnSlowSeconds = 90;
constexpr double kSlowSeconds = 300;
constexpr double kVerySlowSeconds = 500;
constexpr double kTiedSeconds = 5;
constexpr size_t kOneBatch = 100;
constexpr size_t kBatchOfFour = 4;
constexpr size_t kFourteenTests = 14;
constexpr size_t kMostGuestsOfARange = 488;
constexpr size_t kFirstBatchOfTheGate = 40;

TEST(MeasuredSeconds, ReadsTheMedianOfEachRowOfGuestLimits) {
  absl::btree_map<std::string, double> seconds = MeasuredSeconds(
      "# comment\n"
      "GUEST_LIMITS = {\n"
      "    \"//test/qemu:a_test\": (\"short\", 5, 4, 5.9, \"2026-12-21\", "
      "\"plain\"),\n"
      "    \"//test/qemu:b_test_6_12\": (\"moderate\", 20, 23.5, 60, "
      "\"2026-12-21\", \"coverage\"),\n"
      "}\n");
  EXPECT_THAT(seconds,
              ::testing::ElementsAre(
                  ::testing::Pair("//test/qemu:a_test", kMedianOfA),
                  ::testing::Pair("//test/qemu:b_test_6_12", kMedianOfB)));
}

// What is no row of a table of rows is left out: a line that does not start a
// label, a label that does not end, a label with no row after it, a row with
// no median and one whose median is no number.
TEST(MeasuredSeconds, LeavesOutWhatIsNoRow) {
  EXPECT_THAT(MeasuredSeconds("\"//t:open\n"
                              "\"//t:list\",\n"
                              "\"//t:few\": (\"short\", 1)\n"
                              "\"//t:odd\": (\"short\", 1, \"x\", 2),\n"
                              "x = \"//t:inside\": (\"short\", 1, 2, 3)\n"),
              ::testing::IsEmpty());
  EXPECT_THAT(MeasuredSeconds(""), ::testing::IsEmpty());
}

// The order of the batches of the second round (CoverageBatches).
TEST(CoverageBatches, TheRangesOwnFirstThenTheRestQuickFirst) {
  BatchOrder order;
  order.range_own = {"//t:own_slow", "//t:own_quick", "//t:own_unmeasured"};
  order.seconds = {{"//t:own_slow", kOwnSlowSeconds},
                   {"//t:own_quick", 1},
                   {"//t:slow", kSlowSeconds},
                   {"//t:quick", kQuickSeconds},
                   {"//t:middle", kMiddleSeconds}};
  std::vector<std::vector<std::string>> batches =
      CoverageBatches({"//t:slow", "//t:quick", "//t:own_slow",
                       "//t:own_unmeasured", "//t:own_quick", "//t:middle"},
                      order, kOneBatch);
  ASSERT_EQ(batches.size(), 1u);
  EXPECT_THAT(batches[0],
              ::testing::ElementsAre("//t:own_quick", "//t:own_slow",
                                     "//t:own_unmeasured", "//t:quick",
                                     "//t:middle", "//t:slow"));
}

// A test with no row (the class eternal) is unmeasured, and so costs the most:
// it comes after the measured tests of its group, not before them as a cost of
// zero would put it, and the unmeasured go by label.
TEST(CoverageBatches, AnUnmeasuredTestComesAfterTheMeasuredOnesOfItsGroup) {
  BatchOrder order;
  order.seconds = {{"//t:slow", kVerySlowSeconds}, {"//t:quick", 1}};
  std::vector<std::vector<std::string>> batches = CoverageBatches(
      {"//t:eternal_b", "//t:slow", "//t:eternal_a", "//t:quick"}, order,
      kOneBatch);
  ASSERT_EQ(batches.size(), 1u);
  EXPECT_THAT(batches[0],
              ::testing::ElementsAre("//t:quick", "//t:slow", "//t:eternal_a",
                                     "//t:eternal_b"));
}

TEST(CoverageBatches, TheSameOrderWhateverTheOrderOfTheInput) {
  BatchOrder order;
  order.seconds = {
      {"//t:a", kTiedSeconds}, {"//t:b", kTiedSeconds}, {"//t:c", 1}};
  std::vector<std::string> tests = {"//t:b", "//t:c", "//t:a", "//t:d"};
  std::vector<std::vector<std::string>> forward =
      CoverageBatches(tests, order, 2);
  absl::c_reverse(tests);
  EXPECT_EQ(CoverageBatches(tests, order, 2), forward);
  // Ties go by label, the unmeasured //t:d is last, and the batches are cut in
  // that order: [c, a], [b, d].
  EXPECT_THAT(forward,
              ::testing::ElementsAre(::testing::ElementsAre("//t:c", "//t:a"),
                                     ::testing::ElementsAre("//t:b", "//t:d")));
}

// Each batch is twice the size of the one before, the last is what is left,
// and no test is lost or repeated.
TEST(CoverageBatches, EachBatchIsTwiceTheSizeOfTheOneBefore) {
  std::vector<std::string> tests;
  tests.reserve(kFourteenTests + 1);
  for (size_t n = 0; n < kFourteenTests; ++n) {
    tests.emplace_back(absl::StrCat("//t:t", n));
  }
  tests.emplace_back("//t:t3");
  std::vector<std::vector<std::string>> batches =
      CoverageBatches(tests, BatchOrder(), kBatchOfFour);
  ASSERT_EQ(batches.size(), 3u);
  EXPECT_EQ(batches[0].size(), 4u);
  EXPECT_EQ(batches[1].size(), kBatchOfFour * 2);
  EXPECT_EQ(batches[2].size(), 2u);
  EXPECT_THAT(CoverageBatches({}, BatchOrder(), kBatchOfFour),
              ::testing::IsEmpty());
}

// The sizes of the gate: 488 guests (the most a past range had) are four
// batches of 40, 80, 160 and 208.
TEST(CoverageBatches, FourHundredAndEightyEightGuestsAreFourBatches) {
  std::vector<std::string> tests;
  tests.reserve(kMostGuestsOfARange);
  for (size_t n = 0; n < kMostGuestsOfARange; ++n) {
    tests.emplace_back(absl::StrCat("//t:g", n));
  }
  std::vector<std::vector<std::string>> batches =
      CoverageBatches(tests, BatchOrder(), kFirstBatchOfTheGate);
  ASSERT_EQ(batches.size(), 4u);
  EXPECT_EQ(batches[0].size(), kFirstBatchOfTheGate);
  EXPECT_EQ(batches[1].size(), kFirstBatchOfTheGate * 2);
  EXPECT_EQ(batches[2].size(), kFirstBatchOfTheGate * 4);
  EXPECT_EQ(batches[3].size(),
            kMostGuestsOfARange - (kFirstBatchOfTheGate * 7));
}

TEST(FormatLostTests, NamesEveryLostTestOnALineOfItsOwn) {
  EXPECT_EQ(FormatLostTests({"//a:t"}),
            "1 test the gate runs at BASE no longer runs at TIP:\n  //a:t");
  EXPECT_EQ(FormatLostTests({"//a:t", "//a:u"}),
            "2 tests the gate runs at BASE no longer run at TIP:\n  //a:t\n"
            "  //a:u");
  std::vector<std::string> many = {"//a:t0", "//a:t1", "//a:t2",  "//a:t3",
                                   "//a:t4", "//a:t5", "//a:t6",  "//a:t7",
                                   "//a:t8", "//a:t9", "//a:t10", "//a:t11"};
  EXPECT_EQ(FormatLostTests(many),
            "12 tests the gate runs at BASE no longer run at TIP:\n  //a:t0\n"
            "  //a:t1\n  //a:t2\n  //a:t3\n  //a:t4\n  //a:t5\n  //a:t6\n"
            "  //a:t7\n  //a:t8\n  //a:t9\n  //a:t10\n  //a:t11");
}

// The options that only the coverage build has: coverage's own lines and those
// of the configurations they name, however deep.
TEST(CoverageOptions, AreCoveragesLinesAndThoseOfTheConfigsTheyName) {
  EXPECT_THAT(
      CoverageOptions("build --copt=-O2\n"
                      "coverage  --config=cov # why\n"
                      "#coverage --copt=-g\n"
                      "build:cov --config=deep\n"
                      "test:deep --copt=-g\n"
                      "build:other --copt=-g\n"
                      "coverage:asan --config=asan\n"
                      "build:asan --copt=-g\n"
                      "\n"
                      "\tcoverage \\\n--copt=-O1"),
      ::testing::ElementsAre("coverage --config=cov", "build:cov --config=deep",
                             "test:deep --copt=-g", "coverage --copt=-O1"));
  EXPECT_THAT(CoverageOptions(""), ::testing::IsEmpty());
}

// A configuration is found whichever line comes first, and two that name each
// other end the search.
TEST(CoverageOptions, FindAConfigurationInAnyOrder) {
  EXPECT_THAT(CoverageOptions("build:b --config=a\nbuild:a --config=b\n"
                              "coverage --config=a\n"),
              ::testing::ElementsAre("build:b --config=a", "build:a --config=b",
                                     "coverage --config=a"));
}

TEST(CoverageOptions, TheRealBazelrcNamesItsCoverageBuild) {
  absl::StatusOr<std::string> text =
      ReadFileToString(RequiredVariable("BAZELRC"));
  ASSERT_TRUE(text.ok()) << text.status();
  EXPECT_THAT(
      CoverageOptions(*text),
      ::testing::Contains("build:coverage_build --collect_code_coverage"));
}

// The calls of MODULE.bazel that fetch the model checker: found by their
// `name`, whole, without comments, whichever line of one changes.
TEST(NamedCalls, AreTheCallsThatNameOneOfTheNames) {
  constexpr std::string_view kText =
      "module(name = \"x\")\n\n# the jar\nhttp_file(\n    name = \"jar\",\n"
      "# inside\n    sha256 = \"1\",\n)\n\nhttp_file(\n    name = \"other\",\n"
      ")\nuse_repo(x, \"jar\")\nhttp_file(\n    name = \"jar2\",\n)\n";
  EXPECT_THAT(NamedCalls(kText, {"jar", "jar2"}),
              ::testing::ElementsAre(
                  "http_file(\n    name = \"jar\",\n    sha256 = \"1\",\n)\n",
                  "http_file(\n    name = \"jar2\",\n)\n"));
  EXPECT_THAT(NamedCalls(kText, {"missing"}), ::testing::IsEmpty());
  EXPECT_THAT(NamedCalls("", {"jar"}), ::testing::IsEmpty());
}

// A call is named by either quote and any spacing; a comment, indented or
// not, belongs to no call's text.
TEST(NamedCalls, ReadEitherQuoteAnySpacingAndIndentedComments) {
  EXPECT_THAT(NamedCalls("a(\n    name='jar',\n)\n", {"jar"}),
              ::testing::SizeIs(1));
  EXPECT_THAT(NamedCalls("a(\n  name   =   \"jar\",\n)\n", {"jar"}),
              ::testing::SizeIs(1));
  EXPECT_THAT(NamedCalls("a(name = \"jar\")\n", {"jar"}), ::testing::SizeIs(1));
  EXPECT_THAT(NamedCalls("a(\n    rename = \"jar\",\n)\n", {"jar"}),
              ::testing::IsEmpty());
  EXPECT_THAT(NamedCalls("a(\n    name = \"jar2\",\n)\n", {"jar"}),
              ::testing::IsEmpty());
  EXPECT_THAT(NamedCalls("a(\n    name = \"jar\n)\n", {"jar"}),
              ::testing::IsEmpty());
  // A `name` that is no keyword argument of the call, or is another value,
  // does not hide the one that is; one at the very start of the text counts.
  EXPECT_THAT(NamedCalls("a(\n    name,\n    name = 5,\n    name =\n"
                         "    name = \"jar\",\n)\n",
                         {"jar"}),
              ::testing::SizeIs(1));
  EXPECT_THAT(NamedCalls("name = \"jar\"\n", {"jar"}), ::testing::SizeIs(1));
  EXPECT_THAT(NamedCalls("a(name = \"jar')\n", {"jar"}), ::testing::IsEmpty());
  EXPECT_THAT(NamedCalls("a(name = ", {"jar"}), ::testing::IsEmpty());
  EXPECT_THAT(NamedCalls("a(name = \"jar", {"jar"}), ::testing::IsEmpty());
  EXPECT_EQ(NamedCalls("a(\n    # note\n    name = \"jar\",\n)\n", {"jar"}),
            NamedCalls("a(\n    name = \"jar\",\n)\n", {"jar"}));
}

// A call ends where its parentheses close, not at a line that starts in
// column 0 or with a tab: a hash there is still the call's, and a bracket in
// a string or a comment moves nothing.
TEST(NamedCalls, ACallEndsWhereItsParenthesesClose) {
  std::vector<std::string> calls = NamedCalls(
      "http_file(\n    name = \"jar\",\nsha256 = \"1\",\n\tdir = 2,\n"
      "    urls = [\"a)b\"],  # (\n)\nother(\n    name = \"x\",\n)\n",
      {"jar", "x"});
  ASSERT_THAT(calls, ::testing::SizeIs(2));
  EXPECT_THAT(calls[0], HasSubstr("sha256 = \"1\""));
  EXPECT_THAT(calls[0], HasSubstr("\tdir = 2"));
  EXPECT_THAT(calls[0], HasSubstr("urls = [\"a)b\"]"));
  EXPECT_THAT(calls[1], ::testing::StartsWith("other("));
}

// kCheckerPins is tied to the tree's MODULE.bazel: one call per pin, so a
// rename that the gate cannot read is a failing test here.
TEST(NamedCalls, TheRealModuleBazelHasOneCallPerPin) {
  absl::StatusOr<std::string> text =
      ReadFileToString(RequiredVariable("MODULE_BAZEL"));
  ASSERT_TRUE(text.ok()) << text.status();
  for (std::string_view pin : kCheckerPins) {
    EXPECT_THAT(NamedCalls(*text, {pin}), ::testing::SizeIs(1)) << pin;
  }
}

// What Bazel says of a file a rule names that is not in the tree.
TEST(MissingInputs, AreTheFilesBazelSaysAreNotThere) {
  EXPECT_THAT(
      MissingInputs("ERROR: /w/formal/BUILD.bazel:1:8: missing input file "
                    "'//formal:m.tla'\nERROR: missing input file "
                    "'//formal:n.cfg'\n"
                    "ERROR: missing input file '//formal:m.tla'\n"),
      ::testing::ElementsAre("//formal:m.tla", "//formal:n.cfg"));
  // Another error naming a target is not a missing file.
  EXPECT_THAT(MissingInputs("ERROR: x: no such target '//formal:n.cfg': "
                            "target 'n.cfg' not declared\n"),
              ::testing::IsEmpty());
  EXPECT_THAT(MissingInputs("ERROR: something else\n"), ::testing::IsEmpty());
}

TEST(IsDiffCoverageFile, IsASourceOrHeaderOfToolsIncludingTheGuestHelpers) {
  EXPECT_TRUE(IsDiffCoverageFile("tools/history_gate.cc"));
  EXPECT_TRUE(IsDiffCoverageFile("tools/history_gate.h"));
  // The C guest helpers carry records and are judged (F4022).
  EXPECT_TRUE(IsDiffCoverageFile("tools/base/testutil.c"));
  EXPECT_TRUE(IsDiffCoverageFile("tools/base/waitexit.c"));
  EXPECT_FALSE(IsDiffCoverageFile("tools/agents/x.cc"));
  // The reproducers of kernel bugs are in no coverage object.
  EXPECT_FALSE(IsDiffCoverageFile(
      "tools/kernel_bugs/ext4_casefold_tune/casefold_helper.c"));
  EXPECT_FALSE(IsDiffCoverageFile("tools/base/testutil.sh"));
}

// dcfs's own files are judged as CI judges them, in two rounds of tests.
TEST(IsDiffCoverageFile, IsASourceOrHeaderOfDcfs) {
  EXPECT_TRUE(IsDiffCoverageFile("dcfs/main.cc"));
  EXPECT_TRUE(IsDiffCoverageFile("bedrock/testonly/files.h"));
  EXPECT_FALSE(IsDiffCoverageFile("dcfs/schema.sql"));
  EXPECT_FALSE(IsDiffCoverageFile("dcfsx/main.cc"));
  EXPECT_TRUE(IsProductFile("dcfs/main.cc"));
  EXPECT_TRUE(IsProductFile("bedrock/syscalls.cc"));
  EXPECT_TRUE(IsProductFile("fusewire/fuse_wire.cc"));
  EXPECT_FALSE(IsProductFile("tools/dcfs/main.cc"));
}

// A file the range changes brings tests of its own to the first round unless
// it is dcfs's (every guest depends on those), a tool's, or no source of a
// test (a header, a BUILD file, a .bzl file, a data file).
TEST(BringsOwnTests, OnlyASourceOutsideDcfsAndToolsDoes) {
  EXPECT_TRUE(BringsOwnTests("test/qemu/guest/atime.cc"));
  EXPECT_TRUE(BringsOwnTests("test/qemu/guest/atime.sh"));
  EXPECT_TRUE(BringsOwnTests("bench/bench.cc"));
  EXPECT_FALSE(BringsOwnTests("dcfs/main.cc"));
  EXPECT_FALSE(BringsOwnTests("fusewire/fuse_wire.cc"));
  EXPECT_FALSE(BringsOwnTests("tools/widget.cc"));
  EXPECT_TRUE(BringsOwnTests("test/qemu/waitexit.c"));
  EXPECT_TRUE(BringsOwnTests("dcfsx/main.cc"));
  for (std::string_view other :
       {"test/qemu/guest/guest.h", "test/qemu/BUILD.bazel",
        "test/qemu/guest_limits.bzl", "test/qemu/test_needs.txt",
        "docs/coverage.md"}) {
    EXPECT_FALSE(BringsOwnTests(other)) << other;
  }
}

// The findings of //tools/diff_coverage:check: `FILE:LINE: WHAT` or
// `FILE: WHAT`.
TEST(OpenProductFiles, AreThoseAFindingNames) {
  std::vector<std::string> judged = {"dcfs/a.cc", "dcfs/a.cc.h", "dcfs/b.h",
                                     "tools/widget.cc"};
  EXPECT_THAT(
      OpenProductFiles("dcfs/a.cc:3: branch 0.1 was never taken:   if (x) {\n"
                       "tools/widget.cc:3: line has no hit: }\n"
                       "diff_coverage: FAIL: 2 uncovered\n",
                       judged),
      ::testing::ElementsAre("dcfs/a.cc"));
  EXPECT_THAT(
      OpenProductFiles("dcfs/a.cc: no coverage record: no record\n"
                       "dcfs/b.h:9: listed in docs/coverage.md: no way there\n",
                       judged),
      ::testing::ElementsAre("dcfs/a.cc"));
}

// A verdict that names none narrows nothing.
TEST(OpenProductFiles, AreAllOfThemWhereNoFindingNamesOne) {
  std::vector<std::string> judged = {"dcfs/a.cc", "dcfs/b.h",
                                     "tools/widget.cc"};
  for (std::string_view verdict : {"", "tools/widget.cc:3: line has no hit\n",
                                   "in dcfs/a.cc:3 a branch\n"}) {
    EXPECT_THAT(OpenProductFiles(verdict, judged),
                ::testing::ElementsAre("dcfs/a.cc", "dcfs/b.h"))
        << verdict;
  }
}

TEST(RoundsOf, DcfssOwnTestsComeFirstAndTheOthersSecond) {
  CoverageRounds rounds =
      RoundsOf({"//dcfs:status_test", "//test/qemu:boot_test",
                "//dcfs/testonly:files_test", "//dcfsx:a_test",
                "//fusewire:fuse_wire_test",
                "//fusewire/testonly:observed_test", "//tools:b_test"});
  EXPECT_THAT(rounds.own, ::testing::ElementsAre("//dcfs:status_test",
                                                 "//dcfs/testonly:files_test",
                                                 "//fusewire:fuse_wire_test",
                                                 "//fusewire/testonly:"
                                                 "observed_test"));
  EXPECT_THAT(rounds.others,
              ::testing::ElementsAre("//test/qemu:boot_test", "//dcfsx:a_test",
                                     "//tools:b_test"));
}

// The benchmarks' own code is judged too (F4042): the tests that run it are
// few (TestsThatCover), so the gate can afford to.
TEST(IsDiffCoverageFile, IsASourceOrHeaderOfBench) {
  EXPECT_TRUE(IsDiffCoverageFile("bench/dcfs_bench.cc"));
  EXPECT_TRUE(IsDiffCoverageFile("bench/flags.h"));
  EXPECT_FALSE(IsDiffCoverageFile("bench/BUILD.bazel"));
  EXPECT_FALSE(IsDiffCoverageFile("bench/notes.md"));
  EXPECT_FALSE(IsDiffCoverageFile("benchmarks/x.cc"));
}

// dcfs_bench is carried in the initramfs of every guest test; the bench_ ones
// run its benchmarks, and the others its helper subcommands at most, which the
// host tests cover.
TEST(TestsThatCover, ABenchFileKeepsHostTestsAndTheBenchGuestsOnly) {
  std::vector<std::string> tests = {
      "//tools:bench_flags_test",          "//test/qemu:atime_test_ext4",
      "//test/qemu:bench_smoke_test_ext4", "//test/qemu:boot_test",
      "//test/qemu:bench_readdir_test",    "//tools:dcfs_bench_args_test",
      "//test/qemu:benchmark_other_test",
  };
  EXPECT_THAT(TestsThatCover("bench/process.cc", tests),
              ::testing::ElementsAre("//tools:bench_flags_test",
                                     "//test/qemu:bench_smoke_test_ext4",
                                     "//test/qemu:bench_readdir_test",
                                     "//tools:dcfs_bench_args_test"));
}

TEST(TestsThatCover, AnyOtherFileKeepsEveryTest) {
  std::vector<std::string> tests = {"//tools:a_test",
                                    "//test/qemu:atime_test_ext4"};
  EXPECT_EQ(TestsThatCover("tools/history_gate.cc", tests), tests);
  EXPECT_EQ(TestsThatCover("dcfs/main.cc", tests), tests);
}

// Bazel restarts a test run by itself when the remote cache has lost an input
// ("Lost inputs no longer available remotely"), and prints a summary line for
// each attempt. The log is the AFTER run of a gate at Bazel 9.2.0: four
// attempts, 30 inputs lost.
std::string AfterAttemptsLog() {
  absl::StatusOr<std::string> text =
      ReadFileToString(RequiredVariable("AFTER_LOST_INPUTS"));
  EXPECT_TRUE(text.ok()) << text.status();
  return text.ok() ? *text : "";
}

TEST(AttemptsOf, ARunBazelRestartedItselfIsEveryAttemptAndEveryLostInput) {
  TestAttempts attempts = AttemptsOf(AfterAttemptsLog());
  EXPECT_THAT(attempts.run, ::testing::ElementsAre(1538, 17, 0, 0));
  EXPECT_EQ(attempts.total, 2059);
  EXPECT_EQ(attempts.lost_inputs, 30);
}

TEST(AttemptsOf, ARunOfOneAttemptWithNoLossIsPlain) {
  TestAttempts attempts =
      AttemptsOf("Executed 3 out of 9 tests: 9 tests pass.\n");
  EXPECT_THAT(attempts.run, ::testing::ElementsAre(3));
  EXPECT_EQ(attempts.total, 9);
  EXPECT_EQ(attempts.lost_inputs, 0);
  TestAttempts none = AttemptsOf("INFO: Build completed successfully\n");
  EXPECT_THAT(none.run, ::testing::IsEmpty());
  EXPECT_EQ(none.total, 0);
}

// The lost inputs are counted from the errors that say so, not from a line
// that only quotes the words.
TEST(AttemptsOf, OnlyAnErrorLineThatNamesLostInputsCounts) {
  TestAttempts attempts = AttemptsOf(
      "ERROR: /w/BUILD:1:8: Testing //a:b failed: Lost inputs no longer "
      "available remotely: x (h/1)\n"
      "INFO: Lost inputs no longer available remotely, said in passing\n"
      "ERROR: /w/BUILD:2:8: Testing //a:c failed: a test failed\n");
  EXPECT_EQ(attempts.lost_inputs, 1);
}

// What Bazel 9.2.0 wrote for //tools/diff_coverage:check under a --run_under
// (2026-12-23), some lines left out and the paths cut short.
TEST(ScriptEnvironment, TheVariablesOfARealScript) {
  EXPECT_THAT(
      ScriptEnvironment(
          "cd /b/bin/tools/diff_coverage/check.runfiles/_main && \\\n"
          "  exec env \\\n"
          "    -u JAVA_RUNFILES \\\n"
          "    -u TEST_SRCDIR \\\n"
          "    BUILD_WORKSPACE_DIRECTORY=/home/w/lane-27 \\\n"
          "    UNCHANGED_LINES=tools/unchanged_lines \\\n"
          "  /bin/bash -c '/b/bin/tools/stage /b/bin/tools/diff_coverage/check'"
          " \"$@\""),
      ::testing::Optional(
          ::testing::ElementsAre("-u", "JAVA_RUNFILES", "-u", "TEST_SRCDIR",
                                 "BUILD_WORKSPACE_DIRECTORY=/home/w/lane-27",
                                 "UNCHANGED_LINES=tools/unchanged_lines")));
}

TEST(ScriptEnvironment, AScriptItCannotReadIsNone) {
  EXPECT_EQ(ScriptEnvironment("exit 0\n"), std::nullopt);
  for (std::string_view line : {"    A='b c' \\\n  /b/x \"$@\"",
                                "    A=b\n  /b/x \"$@\"", "    A=b \\"}) {
    EXPECT_EQ(ScriptEnvironment(absl::StrCat("  exec env \\\n", line)),
              std::nullopt)
        << line;
  }
}

// What the gate takes from a workspace link, and what it asks systemd for.
TEST(OutputBaseOfLink, IsWhatPrecedesExecroot) {
  EXPECT_EQ(OutputBaseOfLink("/c/bazel/_bazel_u/ab12/execroot/_main/bazel-out"),
            "/c/bazel/_bazel_u/ab12");
  // A checkout inside another Bazel's sandbox, as this file's sister test
  // makes it on a runner of CI.
  EXPECT_EQ(OutputBaseOfLink("/o/execroot/_main/_tmp/ob/execroot/_main/x"),
            "/o/execroot/_main/_tmp/ob");
}

TEST(OutputBaseOfLink, ALinkToAnythingElseHasNone) {
  EXPECT_EQ(OutputBaseOfLink("/home/u/elsewhere"), std::nullopt);
  EXPECT_EQ(OutputBaseOfLink("/execroot/_main"), std::nullopt);
  EXPECT_EQ(OutputBaseOfLink(""), std::nullopt);
}

TEST(TransientScopeArguments, NameTheSliceOfTheScopeWhenItHasOne) {
  constexpr pid_t kServer = 11;
  constexpr int kWeight = 100;
  std::vector<pid_t> pids = {kServer};
  std::vector<std::string> arguments = TransientScopeArguments(
      "dcfs-after-7.scope", pids, kWeight, "app-dcfs_lanes.slice");
  EXPECT_THAT(
      std::vector<std::string>(arguments.begin() + 9, arguments.end()),
      ::testing::ElementsAre("dcfs-after-7.scope", "fail", "3", "PIDs", "au",
                             "1", "11", "CPUWeight", "t", "100", "Slice", "s",
                             "app-dcfs_lanes.slice", "0"));
}

TEST(TransientScopeArguments, StartATransientScopeOfTheProcesses) {
  constexpr pid_t kGate = 7;
  constexpr pid_t kServer = 11;
  constexpr pid_t kCoverageServer = 12;
  constexpr int kWeight = 1000;
  std::vector<pid_t> pids = {kGate, kServer, kCoverageServer};
  EXPECT_THAT(
      TransientScopeArguments("dcfs-landing-7.scope", pids, kWeight, ""),
      ::testing::ElementsAre(
          "--user", "--quiet", "--timeout=10", "call",
          "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
          "org.freedesktop.systemd1.Manager", "StartTransientUnit",
          "ssa(sv)a(sa(sv))", "dcfs-landing-7.scope", "fail", "2", "PIDs", "au",
          "3", "7", "11", "12", "CPUWeight", "t", "1000", "0"));
}

// The list of the tests a gate kept for the commit it passed (KeptList): read
// back only whole and only under the key it was written with.
std::vector<std::string> Key() {
  return {"commit abc", "split 1", "remote python3 -I x bazel test"};
}
std::vector<std::string> Roots() { return {"//a:all", "//b:all"}; }
absl::btree_set<std::string> Tests() { return {"//a:t", "//b:u"}; }

TEST(KeptListTest, ReadsBackWhatWasWritten) {
  std::optional<KeptList> back =
      ParseKeptList(FormatKeptList(Key(), Roots(), Tests()), Key());
  EXPECT_THAT(back,
              ::testing::Optional(::testing::FieldsAre(Roots(), Tests())));
}

TEST(KeptListTest, AWholeFileGivesItsKeyWhateverItIs) {
  std::optional<ParsedKept> parsed =
      ParseKeptListAnyKey(FormatKeptList(Key(), Roots(), Tests()));
  EXPECT_THAT(parsed,
              ::testing::Optional(::testing::Field(&ParsedKept::key, Key())));
  EXPECT_FALSE(
      ParseKeptListAnyKey("dcfs-history-gate-list 1\nkey 0\n").has_value());
}

TEST(KeptListTest, AnotherKeyIsNoList) {
  std::string text = FormatKeptList(Key(), Roots(), Tests());
  for (size_t n = 0; n < Key().size(); ++n) {
    std::vector<std::string> other = Key();
    other[n] = absl::StrCat(other[n], " changed");
    EXPECT_FALSE(ParseKeptList(text, other).has_value()) << n;
  }
  std::vector<std::string> shorter = Key();
  shorter.pop_back();
  EXPECT_FALSE(ParseKeptList(text, shorter).has_value());
  std::vector<std::string> longer = Key();
  longer.emplace_back("more");
  EXPECT_FALSE(ParseKeptList(text, longer).has_value());
}

TEST(KeptListTest, ACutOffFileIsNoList) {
  std::string text = FormatKeptList(Key(), Roots(), Tests());
  for (size_t cut = 0; cut < text.size(); ++cut) {
    EXPECT_FALSE(ParseKeptList(text.substr(0, cut), Key()).has_value()) << cut;
  }
}

TEST(KeptListTest, ADamagedFileIsNoList) {
  std::string text = FormatKeptList(Key(), Roots(), Tests());
  EXPECT_FALSE(ParseKeptList(absl::StrCat(text, "//c:t\n"), Key()).has_value())
      << "text after the end";
  EXPECT_FALSE(
      ParseKeptList(absl::StrReplaceAll(text, {{"tests 2", "tests 3"}}), Key())
          .has_value())
      << "a count that is not the lines";
  EXPECT_FALSE(
      ParseKeptList(absl::StrReplaceAll(text, {{"roots 2", "roots 1"}}), Key())
          .has_value())
      << "a count that is less than the lines";
  EXPECT_FALSE(ParseKeptList("garbage\n", Key()).has_value());
  EXPECT_FALSE(ParseKeptList(
                   absl::StrReplaceAll(text, {{"tests 2", "tests two"}}), Key())
                   .has_value())
      << "a count that is no number";
  EXPECT_FALSE(
      ParseKeptList(absl::StrReplaceAll(text, {{"\nend\n", "\nfin\n"}}), Key())
          .has_value())
      << "the last line is not end";
  EXPECT_FALSE(ParseKeptList("", Key()).has_value());
  EXPECT_FALSE(
      ParseKeptList(FormatKeptList(Key(), Roots(), {}), Key()).has_value())
      << "a list of no test is no list: a tree whose every test is skipped is "
         "no real tree";
}

TEST(KeptListTest, TheNewestAreKept) {
  constexpr int kLists = 7;
  constexpr size_t kKeep = 4;
  constexpr int64_t kFirstTime = 100;
  std::vector<std::pair<std::string, int64_t>> lists;
  lists.reserve(kLists);
  for (int n = 0; n < kLists; ++n) {
    lists.emplace_back(absl::StrCat("list", n), kFirstTime + n);
  }
  EXPECT_THAT(ListsToPrune(lists, kKeep),
              ::testing::UnorderedElementsAre("list0", "list1", "list2"));
  EXPECT_TRUE(ListsToPrune(lists, kLists).empty());
  EXPECT_TRUE(ListsToPrune({}, kKeep).empty());
}

TEST(KeptListTest, FiftyStayByDefault) { EXPECT_EQ(kKeptLists, 50u); }

TEST(KeptListTest, ListsOfOneSecondArePrunedByNameSoThatTheChoiceIsFixed) {
  constexpr int64_t kSecond = 5;
  std::vector<std::pair<std::string, int64_t>> lists = {
      {"c", kSecond}, {"a", kSecond}, {"b", kSecond}};
  EXPECT_THAT(ListsToPrune(lists, 1), ::testing::ElementsAre("a", "b"));
}

constexpr pid_t kOwnerPid = 4242;
constexpr uid_t kUser = 1000;
constexpr uid_t kOtherUser = 1001;
// st_mode of a directory, a symbolic link and a regular file, mode 0700
// (inode(7): the type is the bits of S_IFMT).
constexpr mode_t kDirectoryMode = 040700;
constexpr mode_t kLinkMode = 0120700;
constexpr mode_t kFileMode = 0100700;

TEST(ScratchOwnerTest, TheFileIsThePidAndTheStartTime) {
  EXPECT_EQ(FormatScratchOwner(kOwnerPid, "98765"), "4242 98765\n");
  EXPECT_EQ(ParseScratchOwner("4242 98765\n"),
            (ScratchOwner{kOwnerPid, "98765"}));
}

TEST(ScratchOwnerTest, AnyOtherTextNamesNoOwner) {
  for (std::string_view text :
       {"", "4242", "4242 \n", "4242 98765 1", "x 98765", "0 98765", "-3 98765",
        "4242 9x", "4242 -9"}) {
    EXPECT_EQ(ParseScratchOwner(text), std::nullopt) << text;
  }
}

// A command name holds spaces and parentheses; the fields are counted from the
// last `)`.
TEST(ScratchOwnerTest, TheStartTimeIsFieldTwentyTwoOfProcStat) {
  std::string tail = "S 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 777 20";
  EXPECT_EQ(StartTimeOfStat(absl::StrCat("42 (history_gate) ", tail)), "777");
  EXPECT_EQ(StartTimeOfStat(absl::StrCat("42 (a b) (c) ", tail)), "777");
  EXPECT_EQ(StartTimeOfStat("42 (cut) S 1 2 3"), std::nullopt);
  EXPECT_EQ(StartTimeOfStat("no parenthesis at all"), std::nullopt);
  // Two spaces: a field that is empty is no start time.
  EXPECT_EQ(StartTimeOfStat("42 (a) S 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 "
                            "17 18  777"),
            std::nullopt);
}

// The text of a /proc/PID/stat whose start time is 777.
constexpr std::string_view kStatOf777 =
    "4242 (gate) S 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 777 20";

TEST(ScratchOwnerTest, AGateWritesItsPidAndItsStartTimeOrNothing) {
  EXPECT_EQ(ScratchOwnerText(kOwnerPid, kStatOf777), "4242 777\n");
  EXPECT_EQ(ScratchOwnerText(kOwnerPid, ""), "");
}

TEST(ScratchOwnerTest, OnlyADirectoryOfTheUserIsTheirs) {
  struct stat found = {};
  found.st_mode = kDirectoryMode;
  found.st_uid = kUser;
  EXPECT_TRUE(IsOwnDirectory(found, kUser));
  EXPECT_FALSE(IsOwnDirectory(found, kOtherUser));
  found.st_mode = kLinkMode;
  EXPECT_FALSE(IsOwnDirectory(found, kUser));
  found.st_mode = kFileMode;
  EXPECT_FALSE(IsOwnDirectory(found, kUser));
}

// What ScratchIsStale says of a directory of kUser whose owner file holds
// `owner`, when the stat file of its process reads as `stat_text`.
absl::StatusOr<bool> Stale(const absl::StatusOr<std::string> &owner,
                           const absl::StatusOr<std::string> &stat_text) {
  struct stat found = {};
  found.st_mode = kDirectoryMode;
  found.st_uid = kUser;
  return ScratchIsStale(
      found, kUser, [&] { return owner; },
      [&](pid_t pid) {
        EXPECT_EQ(pid, kOwnerPid);
        return stat_text;
      });
}

TEST(ScratchIsStaleTest, AnOwnerThatIsGoneOrWhosePidWasReusedLeftIt) {
  absl::Status gone = absl::NotFoundError("no process");
  EXPECT_THAT(Stale("4242 777\n", gone), IsOkAndHolds(true));
  EXPECT_THAT(Stale("4242 776\n", std::string(kStatOf777)), IsOkAndHolds(true));
  EXPECT_THAT(Stale("4242 777\n", std::string(kStatOf777)),
              IsOkAndHolds(false));
  // Nothing usable on either side names no stopped gate.
  EXPECT_THAT(Stale("not a pid\n", gone), IsOkAndHolds(false));
  EXPECT_THAT(Stale("4242 777\n", "cut"), IsOkAndHolds(false));
}

TEST(ScratchIsStaleTest, AFailureToLookIsTheAnswer) {
  absl::Status denied = absl::PermissionDeniedError("denied");
  EXPECT_THAT(Stale(denied, std::string(kStatOf777)),
              StatusIs(absl::StatusCode::kPermissionDenied));
  EXPECT_THAT(Stale("4242 777\n", denied),
              StatusIs(absl::StatusCode::kPermissionDenied));
  auto never = [](auto...) -> absl::StatusOr<std::string> {
    ADD_FAILURE() << "asked";
    return "";
  };
  EXPECT_THAT(ScratchIsStale(denied, kUser, never, never),
              StatusIs(absl::StatusCode::kPermissionDenied));
  // Another user's directory is not even looked into.
  struct stat found = {};
  found.st_mode = kDirectoryMode;
  found.st_uid = kOtherUser;
  EXPECT_THAT(ScratchIsStale(found, kUser, never, never), IsOkAndHolds(false));
}

TEST(PassedTargetsTest, AnyPassedLineOfTheSummaryNamesItsTarget) {
  EXPECT_THAT(
      PassedTargets("//a:t                                  PASSED in 1.0s\n"
                    "//a:u                        (cached) PASSED in 0.1s\n"
                    "//a:v                    (3/4 cached) PASSED in 0.1s\n"
                    "//a:w                                  FAILED in 0.1s\n"
                    "ERROR: //a:x PASSED\n"
                    "PASSED //a:y\n"),
      ::testing::ElementsAre("//a:t", "//a:u", "//a:v"));
}

// The kernel variants a range's changed files bring along.
TEST(IsVariantSourceTest, TestSourcesAndDataCountAndBuildFilesDoNot) {
  for (std::string_view path :
       {"test/qemu/foo_test.cc", "test/env/x.h", "test/qemu/guest/a.sh",
        "test/qemu/spinup_ratchet.txt", "dcfs/testonly/files.cc",
        "bedrock/testonly/files.h", "fusewire/testonly/raw_fuse.h",
        "test/c/helper.c"}) {
    EXPECT_TRUE(IsVariantSource(path)) << path;
  }
  for (std::string_view path :
       {"test/qemu/BUILD.bazel", "test/BUILD", "test/qemu/qemu_test.bzl",
        "test/README.md", "dcfs/testonly/BUILD.bazel", "dcfs/main.cc",
        "tools/test_x.cc", "testing/a.cc", "dcfs/testonly_x/a.cc"}) {
    EXPECT_FALSE(IsVariantSource(path)) << path;
  }
}

constexpr std::string_view kGraph =
    "digraph mygraph {\n"
    "  node [shape=box];\n"
    "  \"//t:a_6_12\"\n"
    "  \"//t:a_6_12\" -> \"//t:a_bin\"\n"
    "  \"//t:a_6_12\" -> \"//t:scripts_a_cpio.cpio.gz\"\n"
    "  \"//t:a_6_12\" -> \"//t:guest/a.sh\"\n"
    "  \"//t:a_bin\" -> \"//t:a.cc\"\n"
    "  \"//t:b_latest\" -> \"//t:scripts_b_cpio.cpio.gz\"\n"
    "  \"//t:b_latest\" -> \"//t:guest/b.sh\"\n"
    "  \"//t:scripts_a_cpio.cpio.gz\" -> \"//t:scripts_a_cpio\"\n"
    "  \"//t:scripts_b_cpio.cpio.gz\" -> \"//t:scripts_b_cpio\"\n"
    "  \"//t:scripts_a_cpio\" -> \"//test/qemu:make_scripts_archive\"\n"
    "  \"//t:scripts_a_cpio\" -> \"//t:guest/a.sh\"\n"
    "  \"//t:scripts_a_cpio\" -> \"//t:guest/b.sh\"\n"
    "  \"//t:scripts_a_cpio\" -> \"//t:guest/init\"\n"
    "  \"//t:scripts_b_cpio\" -> \"//test/qemu:make_scripts_archive\"\n"
    "  \"//t:scripts_b_cpio\" -> \"//t:guest/a.sh\"\n"
    "  \"//t:scripts_b_cpio\" -> \"//t:guest/b.sh\"\n"
    "  \"//t:scripts_b_cpio\" -> \"//t:guest/init\"\n"
    "}\n";

TEST(ParseDependencyGraphTest, EachEdgeIsADependencyOfItsFirstLabel) {
  DependencyGraph graph = ParseDependencyGraph(kGraph);
  EXPECT_THAT(graph.at("//t:a_6_12"),
              ::testing::UnorderedElementsAre(
                  "//t:a_bin", "//t:scripts_a_cpio.cpio.gz", "//t:guest/a.sh"));
  // A label with no edge is a node with none.
  EXPECT_THAT(graph.at("//t:guest/a.sh"), ::testing::IsEmpty());
  EXPECT_THAT(ParseDependencyGraph("not a graph\n"), ::testing::IsEmpty());
}

TEST(TargetsReachingTest, ASourceReachesTheTargetsThatDependOnItThroughRules) {
  absl::btree_map<std::string, absl::btree_set<std::string>> reach =
      TargetsReaching(ParseDependencyGraph(kGraph), {"//t:a.cc"},
                      {"//t:a_6_12", "//t:b_latest"});
  EXPECT_THAT(reach.at("//t:a.cc"), ::testing::ElementsAre("//t:a_6_12"));
}

// Each archive takes every script as an input: a changed script reaches only
// the tests that name it themselves.
TEST(TargetsReachingTest, AnArchiveCarriesNoScriptToItsTests) {
  absl::btree_map<std::string, absl::btree_set<std::string>> reach =
      TargetsReaching(ParseDependencyGraph(kGraph),
                      {"//t:guest/a.sh", "//t:guest/b.sh", "//t:guest/init"},
                      {"//t:a_6_12", "//t:b_latest"});
  EXPECT_THAT(reach.at("//t:guest/a.sh"), ::testing::ElementsAre("//t:a_6_12"));
  EXPECT_THAT(reach.at("//t:guest/b.sh"),
              ::testing::ElementsAre("//t:b_latest"));
  // The archive's other inputs are followed: init is every test's.
  EXPECT_THAT(reach.at("//t:guest/init"),
              ::testing::ElementsAre("//t:a_6_12", "//t:b_latest"));
}

// A graph in which no rule has an edge to the archive tool leaves every
// script reaching every test: the file is over the limit and is printed.
TEST(TargetsReachingTest, AnArchiveNoToolNamesIsFollowed) {
  std::string graph = absl::StrReplaceAll(
      std::string(kGraph), {{"//test/qemu:make_scripts_archive", "//t:other"}});
  absl::btree_map<std::string, absl::btree_set<std::string>> reach =
      TargetsReaching(ParseDependencyGraph(graph), {"//t:guest/a.sh"},
                      {"//t:a_6_12", "//t:b_latest"});
  EXPECT_THAT(reach.at("//t:guest/a.sh"),
              ::testing::ElementsAre("//t:a_6_12", "//t:b_latest"));
}

TEST(TargetsReachingTest, ALabelNoEdgeNamesReachesNothing) {
  EXPECT_THAT(TargetsReaching(ParseDependencyGraph(kGraph), {"//t:gone.cc"},
                              {"//t:a_6_12"})
                  .at("//t:gone.cc"),
              ::testing::IsEmpty());
}

absl::btree_set<std::string> Numbered(size_t from, size_t count) {
  absl::btree_set<std::string> names;
  for (size_t n = from; n < from + count; ++n) {
    names.insert(absl::StrCat("//v:t", n));
  }
  return names;
}

// A limit of four, and the variants of a file counted against it.
constexpr size_t kLimit = 4;
constexpr size_t kAtLimit = kLimit;
constexpr size_t kOverLimit = kLimit + 1;
constexpr size_t kFew = 3;
constexpr size_t kEveryVariant = 50;
constexpr size_t kOtherStart = 10;

TEST(ChooseVariantsTest, AFileWithMoreThanTheLimitBringsNoneOfItsVariants) {
  VariantChoice choice =
      ChooseVariants({{"//a:few.cc", Numbered(0, kFew)},
                      {"//a:limit.cc", Numbered(kOtherStart, kAtLimit)},
                      {"//a:many.cc", Numbered(0, kOverLimit)}},
                     Numbered(0, kEveryVariant), kLimit);
  EXPECT_THAT(choice.over, ::testing::ElementsAre(
                               ::testing::Pair("//a:many.cc", kOverLimit)));
  // The variants of the others run, also those the big file has.
  absl::btree_set<std::string> want = Numbered(0, kFew);
  want.merge(Numbered(kOtherStart, kAtLimit));
  EXPECT_EQ(choice.run, want);
}

TEST(ChooseVariantsTest, AVariantOfAnOverFileRunsWhenAnotherFileReachesIt) {
  VariantChoice choice = ChooseVariants(
      {{"//a:many.cc", Numbered(0, kOverLimit)}, {"//a:one.cc", {"//v:t2"}}},
      Numbered(0, kOverLimit), kLimit);
  EXPECT_THAT(choice.run, ::testing::ElementsAre("//v:t2"));
}

// Only variants count: a base test that depends on the file is no variant.
TEST(ChooseVariantsTest, OnlyVariantsAreCounted) {
  constexpr size_t kTwo = 2;
  VariantChoice choice =
      ChooseVariants({{"//a:x.cc", {"//v:t1", "//v:t2", "//b:base_test"}}},
                     {"//v:t1", "//v:t2"}, kTwo);
  EXPECT_THAT(choice.over, ::testing::IsEmpty());
  EXPECT_THAT(choice.run, ::testing::ElementsAre("//v:t1", "//v:t2"));
}

// A line that is not a whole node or edge says nothing: a quote that is not
// closed, and two labels with no arrow between them.
TEST(ParseDependencyGraphTest, ALineThatIsNoNodeOrEdgeSaysNothing) {
  EXPECT_THAT(ParseDependencyGraph("\"//t:cut\n"), ::testing::IsEmpty());
  DependencyGraph graph = ParseDependencyGraph("\"//t:a\" \"//t:b\"\n");
  EXPECT_THAT(graph, ::testing::ElementsAre(
                         ::testing::Pair("//t:a", ::testing::IsEmpty())));
}

TEST(ParseNotOnTest, ARowWithoutExactlyTwoPartsIsNoRow) {
  EXPECT_THAT(ParseNotOn("//a:x_test\n//a:y_test | 6_12 | latest\n"),
              ::testing::IsEmpty());
}

TEST(SourcedScriptsTest, AScriptOnlyAnArchiveTakesIsSourced) {
  DependencyGraph graph = ParseDependencyGraph(kGraph);
  absl::btree_set<std::string> variants = {"//t:a_6_12", "//t:b_latest"};
  absl::btree_map<std::string, absl::btree_set<std::string>> reach =
      TargetsReaching(
          graph,
          {"//t:guest/a.sh", "//t:guest/b.sh", "//t:guest/init", "//t:a.cc"},
          variants);
  // a.sh and b.sh are each a test's own; init is no script; a.cc no input of
  // an archive.
  EXPECT_THAT(SourcedScripts(graph, reach, variants), ::testing::IsEmpty());
  reach = TargetsReaching(
      ParseDependencyGraph(
          "\"//t:s\" -> \"//t:guest/lib.sh\"\n"
          "\"//t:s\" -> \"//test/qemu:make_scripts_archive\"\n"),
      {"//t:guest/lib.sh"}, variants);
  EXPECT_THAT(
      SourcedScripts(ParseDependencyGraph(
                         "\"//t:s\" -> \"//t:guest/lib.sh\"\n"
                         "\"//t:s\" -> \"//test/qemu:make_scripts_archive\"\n"),
                     reach, variants),
      ::testing::ElementsAre("//t:guest/lib.sh"));
}

TEST(MissingNodesTest, AVariantWithNoNodeIsMissing) {
  DependencyGraph graph = ParseDependencyGraph(kGraph);
  EXPECT_THAT(MissingNodes(graph, {"//t:a_6_12", "//t:b_latest"}),
              ::testing::IsEmpty());
  EXPECT_THAT(MissingNodes(graph, {"//t:a_6_12", "//t:c_latest"}),
              ::testing::ElementsAre("//t:c_latest"));
  EXPECT_THAT(MissingNodes({}, {"//t:a_6_12"}),
              ::testing::ElementsAre("//t:a_6_12"));
}

TEST(ParseNotOnTest, EachRowIsATestAndAKernel) {
  EXPECT_THAT(ParseNotOn("# a comment\n# shrink-only: lines\n\n"
                         "//a:x_test | 6_12\n//a:y_test|latest\n"),
              ::testing::ElementsAre(
                  NotOnRow{.label = "//a:x_test", .kernel = "6_12"},
                  NotOnRow{.label = "//a:y_test", .kernel = "latest"}));
}

TEST(NotOnHitsTest, ATestOfAFileUnderTheLimitIsAHit) {
  constexpr size_t kBig = 41;
  NotOnRow x = {.label = "//a:x_test", .kernel = "6_12"};
  NotOnRow y = {.label = "//a:y_test", .kernel = "latest"};
  std::vector<std::pair<NotOnRow, std::string>> hits =
      NotOnHits({x, y}, {{"//a:f.cc", {x.label}}, {"//a:g.cc", {y.label}}},
                {{"//a:g.cc", kBig}});
  EXPECT_THAT(hits, ::testing::ElementsAre(::testing::Pair(x, "//a:f.cc")));
}

}  // namespace
}  // namespace dcfs
