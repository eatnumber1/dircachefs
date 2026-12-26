// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of the crash states guest/sqlite_durability.sh replays: the real
// guest/sqlite_durability_lib.sh epoch_states, under the declared busybox,
// over a synthetic crash_states log-list, so that a write left out of the
// states (as the first ordinary write of every epoch once was: no tears, the
// WAL writeback never torn) fails here, on the host, not silently in the
// guest. Environment, from BUILD.bazel: BUSYBOX, DURABILITY_LIB.
#include <cstddef>
#include <exception>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/busybox_shell.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using ::dcfs::TestEnvironmentValue;

using ::testing::Contains;
using ::testing::Eq;
using ::testing::HasSubstr;
using ::testing::Not;

// An epoch [10, 16): the FLUSH|FUA journal commit (8 sectors), a mark, a
// 24-sector ordinary write (the WAL writeback: three 4 KiB blocks), an
// 8-sector ordinary write, a FUA write, a 16-sector ordinary write; then the
// next FLUSH at 16 and a write after it.
constexpr char kEntries[] =
    "9 100 8 NONE\n"
    "10 200 8 FLUSH|FUA\n"
    "11 0 0 MARK op3\n"
    "12 300 24 NONE\n"
    "13 400 8 NONE\n"
    "14 500 8 FUA\n"
    "15 600 16 NONE\n"
    "16 700 8 FLUSH|FUA\n"
    "17 800 8 NONE\n";

// The same log with 4096-byte sectors: a 3-sector write is three blocks,
// torn at whole sectors.
constexpr char kEntries4k[] =
    "9 100 1 NONE\n"
    "10 200 1 FLUSH|FUA\n"
    "11 0 0 MARK op3\n"
    "12 300 3 NONE\n"
    "13 400 1 NONE\n"
    "14 500 1 FUA\n"
    "15 600 2 NONE\n"
    "16 700 1 FLUSH|FUA\n"
    "17 800 1 NONE\n";

// What epoch_states printed: the first line "COV <fua> <ordinary> <subsets>
// <taken> <exhaustive|sampled> <torn>" split into fields, and the states.
// The fields of the COV line, counted from the word COV itself.
constexpr size_t kCovSubsets = 3;
constexpr size_t kCovTaken = 4;
constexpr size_t kCovMode = 5;
constexpr size_t kCovTorn = 6;
constexpr size_t kCovFields = 7;

struct States {
  std::vector<std::string> cov;
  std::vector<std::string> lines;
};

class SqliteDurabilityLibTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(BusyboxShell shell, BusyboxShell::Create({"awk"}));
    shell_.emplace(std::move(shell));
  }

  // epoch_states over `entries` with the arguments after the file name.
  States EpochStates(const std::string &entries,
                     const std::vector<std::string> &arguments) {
    EXPECT_THAT(Shell().WriteFile("entries", entries), absl_testing::IsOk());
    std::vector<std::string> args = {TestEnvironmentValue("DURABILITY_LIB"),
                                     Shell().Path("entries")};
    args.insert(args.end(), arguments.begin(), arguments.end());
    absl::StatusOr<std::string> out =
        Shell().Output(". \"$1\"\nshift\nepoch_states \"$@\"\n", args);
    EXPECT_THAT(out, absl_testing::IsOk());
    States states;
    if (!out.ok()) return states;
    std::vector<std::string> all = absl::StrSplit(*out, '\n');
    if (!all.empty() && all.back().empty()) all.pop_back();
    EXPECT_THAT(all, Not(testing::IsEmpty()));
    if (all.empty()) return states;
    states.cov = absl::StrSplit(all.front(), ' ');
    states.lines.assign(all.begin() + 1, all.end());
    return states;
  }

  static size_t Count(const std::vector<std::string> &lines,
                      const std::string &prefix) {
    size_t n = 0;
    for (const std::string &line : lines) {
      n += static_cast<size_t>(absl::StartsWith(line, prefix));
    }
    return n;
  }

  // The shell SetUp made; the tests do not run if it failed.
  BusyboxShell &Shell() {
    if (!shell_.has_value()) std::terminate();
    return *shell_;
  }

  std::optional<BusyboxShell> shell_;
};

// Arguments: from, to, cap, seed, exhaustive, sectors per block.
const absl::NoDestructor<std::vector<std::string>> kWide(
    std::vector<std::string>{"10", "16", "100", "1", "64", "8"});

TEST_F(SqliteDurabilityLibTest, TwoFuaThreeOrdinarySixSubsetsAllTaken) {
  States states = EpochStates(kEntries, (*kWide));
  ASSERT_THAT(states.cov, testing::SizeIs(kCovFields));
  // COV, fua writes, ordinary writes, subsets, then the mode.
  EXPECT_THAT(
      absl::StrCat(states.cov[0], " ", states.cov[1], " ", states.cov[2], " ",
                   states.cov[kCovSubsets], " ", states.cov[kCovMode]),
      Eq("COV 2 3 6 exhaustive"));
}

TEST_F(SqliteDurabilityLibTest, EveryStateHoldsOnlyTheEpochsWrites) {
  States states = EpochStates(kEntries, (*kWide));
  ASSERT_THAT(states.cov, testing::SizeIs(kCovFields));
  size_t taken = 0;
  ASSERT_TRUE(absl::SimpleAtoi(states.cov[kCovTaken], &taken));
  EXPECT_THAT(states.lines, testing::SizeIs(taken))
      << "COV says " << taken << " states";
  // A write outside the epoch (9, 16, 17) or the mark (11) in a state.
  std::regex outside(" (9|11|16|17)( |:|$)");
  for (const std::string &line : states.lines) {
    EXPECT_FALSE(std::regex_search(line, outside))
        << "a state holds a write outside the epoch or the mark: " << line;
  }
}

TEST_F(SqliteDurabilityLibTest, EveryOrdinaryWriteOfSeveralBlocksIsTorn) {
  States states = EpochStates(kEntries, (*kWide));
  ASSERT_THAT(states.cov, testing::SizeIs(kCovFields));
  for (std::string_view cut :
       {"12:0-8", "12:0-16", "12:16-24", "12:8-24", "15:0-8", "15:8-16"}) {
    EXPECT_THAT(states.lines,
                Contains(testing::EndsWith(absl::StrCat(" ", cut))))
        << "no torn state for " << cut
        << ": the first ordinary write too must be torn";
  }
  size_t torn = 0;
  ASSERT_TRUE(absl::SimpleAtoi(states.cov[kCovTorn], &torn));
  EXPECT_THAT(Count(states.lines, "tear"), Eq(torn))
      << "COV says " << torn << " torn states";
  for (const std::string &line : states.lines) {
    if (absl::StartsWith(line, "tear")) {
      EXPECT_THAT(line, Not(HasSubstr(" 13:"))) << "a one-block write was torn";
    }
  }
}

TEST_F(SqliteDurabilityLibTest, FuaPrefixesAndSubsetsWithAllFuaWrites) {
  States states = EpochStates(kEntries, (*kWide));
  for (std::string_view want :
       {"fua 10", "fua 10 14", "subset 10 14 12", "subset 10 14 13 15"}) {
    EXPECT_THAT(states.lines, Contains(Eq(want)))
        << "no state '" << want << "'";
  }
}

TEST_F(SqliteDurabilityLibTest,
       ASampledEpochStaysWithinItsShareAndTearsTheFirst) {
  States states = EpochStates(kEntries, {"10", "16", "4", "1", "2", "8"});
  ASSERT_THAT(states.cov, testing::SizeIs(kCovFields));
  EXPECT_THAT(states.cov[kCovMode], Eq("sampled"))
      << "a share of 4 did not sample";
  size_t taken = 0;
  ASSERT_TRUE(absl::SimpleAtoi(states.cov[kCovTaken], &taken));
  EXPECT_LE(taken, 4u) << "a share of 4 took " << taken << " states ("
                       << states.cov[kCovTorn] << " torn)";
  bool tore_first = false;
  for (const std::string &line : states.lines) {
    tore_first |= absl::StrContains(line, " 12:");
  }
  EXPECT_TRUE(tore_first)
      << "the sampled epoch tore nothing of its first ordinary write";
}

TEST_F(SqliteDurabilityLibTest, TearsFollowTheLogsSectorSize) {
  States states = EpochStates(kEntries4k, {"10", "16", "100", "1", "64", "1"});
  for (std::string_view cut :
       {"12:0-1", "12:2-3", "12:1-3", "15:0-1", "15:1-2"}) {
    EXPECT_THAT(states.lines,
                Contains(testing::EndsWith(absl::StrCat(" ", cut))))
        << "4 KiB sectors: no torn state for " << cut;
  }
}

}  // namespace
}  // namespace dcfs
