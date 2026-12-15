// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of the xfstests gate: the real guest/lib.sh and
// guest/xfstests_lib.sh (the functions guest/xfstests.sh calls) fed canned
// results and lists, under the guest's busybox ash and gawk (Alpine's). The
// gate passes a run whose failures and "not run" tests are exactly the listed
// ones, and rejects every other: an unlisted failure, a listed test that
// passes or does not run, a changed "not run" reason, a missing result, an
// empty run, and lists that name a test twice, a test that does not exist or
// is not run by the set, or a test in two lists.
// Environment, from BUILD.bazel: BUSYBOX, GAWK, LIB_SH, XFSTESTS_LIB.
#include <cstddef>
#include <exception>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/string_view.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/busybox_shell.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using ::dcfs::testonly::TestEnvironmentValue;

namespace fs = std::filesystem;

using ::testing::Eq;

// The ten tests of the shard.
constexpr char kShard[] =
    "generic/001\ngeneric/002\ngeneric/003\ngeneric/004\ngeneric/005\n"
    "generic/006\ngeneric/007\ngeneric/008\ngeneric/009\ngeneric/010\n";

constexpr char kExpected[] =
    "# a comment, then a blank line\n"
    "\n"
    "generic/003 the reason for 003\n"
    "generic/004   another reason, with  spaces\n"
    "generic/090 not in this shard, so not looked at\n";

constexpr char kNotRun[] =
    "# the reasons xfstests gave\n"
    "generic/002 Reflink not supported by scratch filesystem type: fuse\n"
    "generic/009 dmsetup utility required, skipped this test\n"
    "generic/091 not in this shard either\n";

constexpr char kGood[] =
    "generic/001 pass 3\n"
    "generic/002 notrun 1 Reflink not supported by scratch filesystem type: "
    "fuse\n"
    "generic/003 fail 4\n"
    "generic/004 fail 5\n"
    "generic/005 pass 3\n"
    "generic/006 pass 3\n"
    "generic/007 pass 3\n"
    "generic/008 pass 3\n"
    "generic/009 notrun 1 dmsetup utility required, skipped this test\n"
    "generic/010 pass 3\n";

// A reason longer than xfstests_reason keeps (100 bytes).
constexpr size_t kUncutReasonLength = 150;

constexpr char kGateName[] = "TEST xfstests-expected-failures";
constexpr char kListsName[] = "TEST xfstests-lists";

// `got` has `first`, then later `second`, then ends with `last`: the shell
// test's pattern *first*second*last.
::testing::AssertionResult InOrder(const std::string &got,
                                   absl::string_view first,
                                   absl::string_view second,
                                   absl::string_view last) {
  size_t at = got.find(first);
  if (at != std::string::npos) at = got.find(second, at + first.size());
  if (at != std::string::npos && absl::EndsWith(got, last)) {
    return ::testing::AssertionSuccess();
  }
  return ::testing::AssertionFailure()
         << "got '" << got << "', wanted '*" << first << "*" << second << "*"
         << last << "'";
}

class XfstestsGateTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(
        testonly::BusyboxShell shell,
        testonly::BusyboxShell::Create({"basename", "cat", "cut", "dirname",
                                        "grep", "head", "readlink", "sed", "sh",
                                        "sort", "tr", "wc"}));
    shell_.emplace(std::move(shell));
    // (A function that runs the gawk, not a link: Alpine's wrapper finds its
    // tree from its own path.)
    Shell().AddFunction(
        "awk",
        absl::StrCat("'", fs::absolute(TestEnvironmentValue("GAWK")).string(),
                     "' \"$@\""));
    Write("shard", kShard);
    Write("expected", kExpected);
    Write("notrun", kNotRun);
    Write("good", kGood);
  }

  void Write(const std::string &name, const std::string &contents) {
    ASSERT_THAT(Shell().WriteFile(name, contents), absl_testing::IsOk());
  }

  // The shell SetUp made; the tests do not run if it failed.
  testonly::BusyboxShell &Shell() {
    if (!shell_.has_value()) std::terminate();
    return *shell_;
  }

  std::string P(const std::string &name) { return Shell().Path(name); }

  // `function ARGS...` from the real libraries: its output and "rc=<n>".
  std::string RunFn(const std::string &function,
                    const std::vector<std::string> &args) {
    absl::StatusOr<std::string> out = Shell().RunFunction(
        TestEnvironmentValue("LIB_SH"), {TestEnvironmentValue("XFSTESTS_LIB")},
        function, args);
    EXPECT_THAT(out, absl_testing::IsOk());
    return out.ok() ? *out : "";
  }

  // xfstests_gate RESULTS EXPECTED SHARD NOTRUN
  std::string Gate(const std::string &results, const std::string &expected,
                   const std::string &shard, const std::string &notrun) {
    return RunFn("xfstests_gate", {results, expected, shard, notrun});
  }

  // The gate over the good fixtures but for `results`, rejected with `want`.
  void ExpectRejected(const std::string &name, const std::string &want,
                      const std::string &results_file) {
    EXPECT_TRUE(
        InOrder(Gate(P(results_file), P("expected"), P("shard"), P("notrun")),
                absl::StrCat(kGateName, " FAIL ("), want, "\nrc=1\n"))
        << name;
  }

  // The good results with `from` replaced by `to`, written as `name`.
  void Variant(const std::string &name, const std::string &from,
               const std::string &to) {
    ASSERT_NE(std::string(kGood).find(from), std::string::npos) << from;
    Write(name, absl::StrReplaceAll(kGood, {{from, to}}));
  }

  std::optional<testonly::BusyboxShell> shell_;
};

TEST_F(XfstestsGateTest, ARunFailingAndNotRunningExactlyTheListedTestsPasses) {
  EXPECT_TRUE(InOrder(Gate(P("good"), P("expected"), P("shard"), P("notrun")),
                      absl::StrCat(kGateName, " PASS"), "", "\nrc=0\n"));
}

TEST_F(XfstestsGateTest, AnUnlistedFailureIsRejected) {
  Variant("unlisted", "generic/006 pass", "generic/006 fail");
  ExpectRejected("an unlisted failure",
                 "unexpected failure: generic/006 (fail)", "unlisted");
}

TEST_F(XfstestsGateTest, AListedTestThatPassesIsRejected) {
  Variant("fixed", "generic/003 fail", "generic/003 pass");
  ExpectRejected("a listed test that passes",
                 "listed as failing but passed: generic/003", "fixed");
}

TEST_F(XfstestsGateTest, AListedTestThatDidNotRunIsRejected) {
  Variant("notrun_listed", "generic/004 fail 5",
          "generic/004 notrun 1 some reason");
  ExpectRejected("a listed test that did not run",
                 "listed as failing but did not run: generic/004",
                 "notrun_listed");
}

TEST_F(XfstestsGateTest, ATestWithNoResultIsRejected) {
  Variant("missing", "generic/007 pass 3\n", "");
  ExpectRejected("a test with no result", "no result: generic/007", "missing");
}

TEST_F(XfstestsGateTest, ATestThatSlippedIntoNotRunIsRejected) {
  // A test that passed and is now "not run": the probe that broke was
  // xfstests'.
  Variant("slipped", "generic/005 pass 3",
          "generic/005 notrun 1 xfs_io fallocate  failed (old kernel/wrong "
          "fs?)");
  ExpectRejected("a test that slipped into not run",
                 "unexpected not run: generic/005 (xfs_io fallocate failed "
                 "(old kernel/wrong fs?))",
                 "slipped");
}

TEST_F(XfstestsGateTest, ANotRunReasonThatChangedIsRejected) {
  Variant("reason",
          "generic/002 notrun 1 Reflink not supported by scratch filesystem "
          "type: fuse",
          "generic/002 notrun 1 O_DIRECT is not supported");
  ExpectRejected(
      "a not-run reason that changed",
      "not-run reason changed: generic/002 (was \"Reflink not supported by "
      "scratch filesystem type: fuse\", now \"O_DIRECT is not supported\")",
      "reason");
}

TEST_F(XfstestsGateTest, AListedNotRunTestThatRunsIsRejected) {
  Variant("ran",
          "generic/002 notrun 1 Reflink not supported by scratch filesystem "
          "type: fuse",
          "generic/002 pass 2");
  ExpectRejected("a listed not-run test that runs",
                 "listed as not run but ran: generic/002 (pass)", "ran");
}

TEST_F(XfstestsGateTest, AShardOfTestsAllNotRunAsListedIsAccepted) {
  // No floor on how many ran (russ, 2026-12-11): the exact lists decide, in
  // both directions (rejected above: an unlisted test that does not run, a
  // listed one that runs). A shard of ten tests that are all "not run", all as
  // listed, passes.
  std::string results;
  std::string notrun;
  for (std::string_view id :
       {"001", "002", "003", "004", "005", "006", "007", "008", "009", "010"}) {
    absl::StrAppend(&results, "generic/", id, " notrun 1 not supported\n");
    absl::StrAppend(&notrun, "generic/", id, " not supported\n");
  }
  Write("allnotrun", results);
  Write("notrun_all", notrun);
  Write("expected_none", "");
  EXPECT_TRUE(InOrder(
      Gate(P("allnotrun"), P("expected_none"), P("shard"), P("notrun_all")),
      absl::StrCat(kGateName, " PASS"), "", "\nrc=0\n"));
}

TEST_F(XfstestsGateTest, AnEmptyRunIsRejected) {
  Write("empty", "");
  ExpectRejected("an empty run", "no results", "empty");
}

TEST_F(XfstestsGateTest, ReasonsAreNormalizedAndCut) {
  // The reason of a not-run test as the results keep it.
  absl::StatusOr<std::string> got = Shell().Output(
      R"(. "$1"; xfstests_reason "$2")",
      {TestEnvironmentValue("XFSTESTS_LIB"),
       "This test requires at least 5GB free on /mnt/scratch to run\n"
       "second line"});
  ASSERT_THAT(got, absl_testing::IsOk());
  EXPECT_THAT(*got,
              Eq("This test requires at least NGB free on /mnt/scratch to "
                 "run\n"));
  got = Shell().Output(R"(. "$1"; xfstests_reason "$2")",
                       {TestEnvironmentValue("XFSTESTS_LIB"),
                        std::string(kUncutReasonLength, 'x')});
  ASSERT_THAT(got, absl_testing::IsOk());
  // The output is the cut reason and a newline.
  EXPECT_THAT(got->size(), Eq(100u + 1))
      << "xfstests_reason does not cut at 100";
}

TEST_F(XfstestsGateTest, TheListFileKeepsItsOrder) {
  Write("ordered", "# cost order\ngeneric/476 heavy\n\ngeneric/007 light\n");
  EXPECT_THAT(RunFn("xfstests_list_ids", {P("ordered")}),
              Eq("generic/476\ngeneric/007\nrc=0\n"));
}

class XfstestsListsTest : public XfstestsGateTest {
 protected:
  void SetUp() override {
    XfstestsGateTest::SetUp();
    Write("groups_ok", "001 a\n002 b\n003 c\n090 d\n091 e\n");
    Write("selected", "generic/001\ngeneric/002\ngeneric/003\n");
    Write("exp_ok", "generic/001 a\n");
    Write("nr_ok", "generic/002 not supported\n");
    Write("exc_ok", "generic/090 slow\n");
  }

  // xfstests_lists_valid EXPECTED EXCLUDED GROUPLIST NOTRUN SELECTED
  std::string Valid(const std::string &expected, const std::string &excluded,
                    const std::string &notrun) {
    return RunFn(
        "xfstests_lists_valid",
        {P(expected), P(excluded), P("groups_ok"), P(notrun), P("selected")});
  }

  // The lists with one of them replaced by a file holding `contents`.
  void ExpectBad(const std::string &name, const std::string &want,
                 const std::string &replaces, const std::string &contents) {
    Write("bad", contents);
    EXPECT_TRUE(InOrder(Valid(replaces == "expected" ? "bad" : "exp_ok",
                              replaces == "excluded" ? "bad" : "exc_ok",
                              replaces == "notrun" ? "bad" : "nr_ok"),
                        absl::StrCat(kListsName, " FAIL ("), want, "\nrc=1\n"))
        << name;
  }
};

TEST_F(XfstestsListsTest, ValidListsAreAccepted) {
  EXPECT_TRUE(InOrder(Valid("exp_ok", "exc_ok", "nr_ok"),
                      absl::StrCat(kListsName, " PASS"), "", "\nrc=0\n"));
}

TEST_F(XfstestsListsTest, ATestListedTwiceIsRejected) {
  ExpectBad("a test listed twice", "listed twice: generic/001", "expected",
            "generic/001 a\ngeneric/001 b\n");
}

TEST_F(XfstestsListsTest, ATestThatDoesNotExistIsRejected) {
  ExpectBad("a test that does not exist",
            "not a test in the group list: generic/777", "expected",
            "generic/777 a\n");
}

TEST_F(XfstestsListsTest, ReasonlessEntriesAreRejected) {
  ExpectBad("an exclusion with no reason", "no reason: generic/090", "excluded",
            "generic/090\n");
  ExpectBad("an expected failure with no reason", "no reason: generic/001",
            "expected", "generic/001\n");
  ExpectBad("a not-run entry with no reason", "no reason: generic/002",
            "notrun", "generic/002\n");
}

TEST_F(XfstestsListsTest, ATestInTwoListsIsRejected) {
  ExpectBad("a test both expected to fail and excluded",
            "both expected to fail and excluded: generic/001", "excluded",
            "generic/001 x\n");
  ExpectBad("a test both expected to fail and not run",
            "both expected to fail and not run: generic/001", "notrun",
            "generic/001 not supported\n");
  ExpectBad("a test both not run and excluded",
            "both not run and excluded: generic/090", "notrun",
            "generic/090 not supported\n");
}

TEST_F(XfstestsListsTest, AnEntryForATestTheSetDoesNotRunIsRejected) {
  ExpectBad("a not-run entry for a test this set does not run",
            "listed as not run but not run by this set: generic/091", "notrun",
            "generic/091 not supported\n");
  ExpectBad("an expected failure for a test this set does not run",
            "expected to fail but not run by this set: generic/091", "expected",
            "generic/091 a\n");
}

}  // namespace
}  // namespace dcfs
