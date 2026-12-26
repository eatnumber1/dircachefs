// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/xfstests_costs.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::FieldsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Optional;
using ::testing::Pair;

// The lines guest/xfstests.sh prints.
constexpr std::string_view kDcfs =
    "xfstests.sh: shard 1/6: 5 tests, limit 200s each\n"
    "xfstests: generic/001 pass 12s dcfs-cpu=2.500s reads=10 writes=40 "
    "sectors_read=80 sectors_written=900 flushes=30\r\n"
    "xfstests: generic/002 pass 3s dcfs-cpu=0.100s reads=1 writes=5 "
    "sectors_read=8 sectors_written=40 flushes=2\n"
    "xfstests: generic/003 notrun 1s dcfs-cpu=0.000s reads=0 writes=0 "
    "sectors_read=0 sectors_written=0 flushes=0: this test requires a block "
    "device\n"
    "xfstests: generic/004 fail 90s dcfs-cpu=60.000s reads=500 writes=4000 "
    "sectors_read=4000 sectors_written=64000 flushes=1500\n"
    "xfstests: generic/005 pass 5s dcfs-cpu=1.000s reads=2 writes=9 "
    "sectors_read=16 sectors_written=70 flushes=4\n";
constexpr std::string_view kNative =
    "xfstests: generic/001 pass 2s dcfs-cpu=0.000s reads=10 writes=35 "
    "sectors_read=80 sectors_written=880 flushes=8\n"
    "xfstests: generic/002 pass 3s dcfs-cpu=0.000s reads=1 writes=5 "
    "sectors_read=8 sectors_written=40 flushes=2\n"
    "xfstests: generic/003 notrun 1s dcfs-cpu=0.000s reads=0 writes=0 "
    "sectors_read=0 sectors_written=0 flushes=0: this test requires a block "
    "device\n"
    "xfstests: generic/004 pass 10s dcfs-cpu=0.000s reads=500 writes=3900 "
    "sectors_read=4000 sectors_written=63000 flushes=100\n";
// A log of before the lines had the disks' I/O.
constexpr std::string_view kOld =
    "xfstests: generic/001 pass 12s dcfs-cpu=40ticks\n";

TEST(ParseXfstestsCostsTest, ALineHasItsNumbers) {
  EXPECT_THAT(
      ParseXfstestsCosts(kDcfs),
      ElementsAre(
          Pair("generic/001", FieldsAre("pass", 12, 2.5, 40, 900, 30)),
          Pair("generic/002", FieldsAre("pass", 3, 0.1, 5, 40, 2)),
          Pair("generic/003", FieldsAre("notrun", 1, 0.0, 0, 0, 0)),
          Pair("generic/004", FieldsAre("fail", 90, 60.0, 4000, 64000, 1500)),
          Pair("generic/005", FieldsAre("pass", 5, 1.0, 9, 70, 4))));
}

TEST(ParseXfstestsCostsTest, OtherLinesAreNoTestsAndTheLastOfATestCounts) {
  EXPECT_THAT(ParseXfstestsCosts("xfstests.sh: shard 1/6\n"), IsEmpty());
  EXPECT_THAT(ParseXfstestsCosts(kOld), IsEmpty());
  EXPECT_THAT(
      ParseXfstestsCosts(
          "xfstests: generic/001 fail 9s dcfs-cpu=0.500s reads=0 writes=0 "
          "sectors_read=0 sectors_written=0 flushes=0\n"
          "xfstests: generic/001 pass 1s dcfs-cpu=0.250s reads=0 writes=0 "
          "sectors_read=0 sectors_written=0 flushes=0\n"),
      ElementsAre(Pair("generic/001", FieldsAre("pass", 1, 0.25, 0, 0, 0))));
}

TEST(CompareXfstestsCostsTest, TheTestDcfsSlowsMostComesFirst) {
  // generic/004 took 80 s more, 60 of them the daemon computing. generic/005
  // has no native line.
  EXPECT_THAT(CompareXfstestsCosts(kDcfs, kNative),
              IsOkAndHolds(ElementsAre(
                  FieldsAre("generic/004", testing::_,
                            Optional(FieldsAre(10, 80, 20.0, 100, 1000, 1400))),
                  FieldsAre("generic/001", testing::_,
                            Optional(FieldsAre(2, 10, 7.5, 5, 20, 22))),
                  FieldsAre("generic/002", testing::_,
                            Optional(FieldsAre(3, 0, -0.1, 0, 0, 0))),
                  FieldsAre("generic/003", testing::_,
                            Optional(FieldsAre(1, 0, 0.0, 0, 0, 0))),
                  FieldsAre("generic/005", testing::_, Eq(std::nullopt)))));
}

TEST(CompareXfstestsCostsTest, ATestThatIsFasterThroughDcfs) {
  EXPECT_THAT(
      CompareXfstestsCosts(
          "xfstests: generic/001 pass 1s dcfs-cpu=0.500s reads=0 writes=0 "
          "sectors_read=0 sectors_written=0 flushes=0\n",
          "xfstests: generic/001 pass 4s dcfs-cpu=0.000s reads=0 writes=0 "
          "sectors_read=0 sectors_written=0 flushes=0\n"),
      IsOkAndHolds(
          ElementsAre(FieldsAre("generic/001", testing::_,
                                Optional(FieldsAre(4, -3, -3.5, 0, 0, 0))))));
}

TEST(CompareXfstestsCostsTest, ALogWithoutCostLinesIsAnError) {
  EXPECT_THAT(CompareXfstestsCosts(kOld, kNative),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no cost lines in the dcfs log")));
  EXPECT_THAT(CompareXfstestsCosts(kDcfs, ""),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("no cost lines in the native log")));
}

class XfstestsCostsProgramTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(std::string directory, ScriptNewDirectory("logs"));
    dcfs_ = absl::StrCat(directory, "/dcfs.log");
    native_ = absl::StrCat(directory, "/native.log");
    ASSERT_THAT(ScriptWriteFile(dcfs_, kDcfs), IsOk());
    ASSERT_THAT(ScriptWriteFile(native_, kNative), IsOk());
  }

  // Runs `script` in a shell whose $0 is the program and $1... are `args`.
  static absl::StatusOr<ScriptOutcome> Run(std::string_view script,
                                           std::vector<std::string> args) {
    args.insert(args.begin(), {"-c", std::string(script),
                               ScriptPathFromEnv("XFSTESTS_COSTS")});
    return RunScript("/bin/sh", args);
  }

  std::string dcfs_;
  std::string native_;
};

TEST_F(XfstestsCostsProgramTest, TheTable) {
  constexpr std::string_view kTop =
      "test         status  dcfs_s  native_s  extra_s  cpu_s  waiting_s  "
      "extra_writes  extra_flushes  extra_sectors_written\n"
      "generic/004  fail    90      10        80       60.0   20.0       "
      "100           1400           1000\n"
      "generic/001  pass    12      2         10       2.5    7.5        "
      "5             22             20\n";
  EXPECT_THAT(Run(R"("$0" "$@")", {dcfs_, native_, "--top=2"}),
              IsOkAndHolds(FieldsAre(0, kTop)));
  EXPECT_THAT(
      Run(R"("$0" "$@")", {dcfs_, native_}),
      IsOkAndHolds(FieldsAre(
          0, HasSubstr("generic/005  pass    5       -         -        "
                       "1.0    -          -             -              "
                       "-\n"))));
}

TEST_F(XfstestsCostsProgramTest, WhatItCannotDo) {
  for (const std::vector<std::string> &args :
       std::vector<std::vector<std::string>>{
           {}, {dcfs_}, {dcfs_, native_, "--top=two"}}) {
    EXPECT_THAT(Run(R"("$0" "$@")", args),
                IsOkAndHolds(FieldsAre(2, HasSubstr("usage: "))));
  }
  EXPECT_THAT(Run(R"("$0" "$@")", {dcfs_, "/no/such/log"}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("/no/such/log"))));
  EXPECT_THAT(Run(R"("$0" "$@")", {"/no/such/log", native_}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("/no/such/log"))));
  EXPECT_THAT(Run(R"("$0" "$@")", {dcfs_, "/dev/null"}),
              IsOkAndHolds(FieldsAre(1, HasSubstr("in the native log"))));
  EXPECT_THAT(
      Run(R"("$0" "$@" >/dev/full)", {dcfs_, native_}),
      IsOkAndHolds(FieldsAre(1, HasSubstr("writing the table failed"))));
}

}  // namespace
}  // namespace dcfs
