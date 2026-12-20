// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of the pure parts of the history gate (tools/history_gate.h):
// RemoteFailureKinds, which names why a Bazel run ended with exit 34, from the
// lines Bazel printed on 2026-12-16, and FirstErrors, which quotes the errors
// of a failed analysis of the tree under coverage.
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/history_gate.h"

namespace dcfs {
namespace {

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

// The builds a file of expected numbers has rows for (test/qemu/README.md,
// "Expected numbers": `<build> | <step> | <metric> | <value>`).
TEST(ExpectedBuilds, AreTheDistinctFirstFieldsOfTheRowsInOrder) {
  EXPECT_THAT(ExpectedBuilds("# header | with | bars | here\n"
                             "\n"
                             "plain | a | count | 1\n"
                             "plain | b | count | 2\n"
                             "ubsan | a | count | 1\n"
                             "asan|a|count|1\n"
                             "coverage | a | count | 1\n"),
              ::testing::ElementsAre("plain", "ubsan", "asan", "coverage"));
}

TEST(ExpectedBuilds, ARowWithNoBuildIsNoBuild) {
  EXPECT_THAT(ExpectedBuilds(" | a | count | 1\n | b | count | 2\n"),
              ::testing::IsEmpty());
}

TEST(ExpectedBuilds, ATextWithNoRowsHasNoBuilds) {
  EXPECT_THAT(ExpectedBuilds(""), ::testing::IsEmpty());
  EXPECT_THAT(ExpectedBuilds("# only a comment\nfree text\n"),
              ::testing::IsEmpty());
}

TEST(LabelFile, IsThePathOfTheFileTheLabelNames) {
  EXPECT_EQ(LabelFile("//test/qemu:guest/cancel.expected"),
            "test/qemu/guest/cancel.expected");
  EXPECT_EQ(LabelFile("//:x.expected"), "x.expected");
  EXPECT_EQ(LabelFile("a/b:c"), "a/b/c");
  EXPECT_EQ(LabelFile("//a/b"), "a/b");
}

}  // namespace
}  // namespace dcfs
