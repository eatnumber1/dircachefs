// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The pynfs differential runs in several guests (BUILD.bazel, PYNFS_SHARDS):
// every code of third_party/pynfs/locking_tests.txt is in exactly one of
// them, and each guest is given its shard's codes. A code in no shard would
// run nowhere, and the runner judges only the codes a guest asks for.
// Environment, from BUILD.bazel: PYNFS_LIST, PYNFS_BASELINE, PYNFS_SHARDS,
// PYNFS_SHARD_ARGS.
#include <fstream>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "gtest/gtest.h"
#include "test/qemu/environment_of_this_process.h"

namespace dcfs {
namespace {

using ::dcfs::testonly::EnvironmentValueOfThisProcess;

// The codes of the checked-in list: its lines but the blank ones and the
// comments (third_party/pynfs/pynfs_tests.cc:ParsePynfsTestList).
std::set<std::string> ListedCodes() {
  std::set<std::string> codes;
  std::ifstream list(EnvironmentValueOfThisProcess("PYNFS_LIST"));
  std::string line;
  while (std::getline(list, line)) {
    if (!line.empty() && line[0] != '#') codes.insert(line);
  }
  return codes;
}

TEST(PynfsShardsTest, EveryListedCodeIsInExactlyOneShard) {
  std::set<std::string> listed = ListedCodes();
  ASSERT_FALSE(listed.empty())
      << "no code read from " << EnvironmentValueOfThisProcess("PYNFS_LIST");
  std::set<std::string> sharded;
  for (std::string_view shard :
       absl::StrSplit(EnvironmentValueOfThisProcess("PYNFS_SHARDS"), ';')) {
    EXPECT_FALSE(shard.empty()) << "a shard with no code runs the whole list";
    for (std::string_view code : absl::StrSplit(shard, ',')) {
      EXPECT_TRUE(sharded.emplace(code).second) << code << " is in two shards";
    }
  }
  EXPECT_EQ(sharded, listed);
}

// A guest calls a baseline entry stale only for a code it asked for
// (pynfs_runner.cc, Compare): no guest runs the whole list any more, so an
// entry for a code that no shard has (a dependency --rundeps runs, a code
// taken off the list) would never be called stale, and would accept that
// failure when it came back.
TEST(PynfsShardsTest, EveryBaselineEntryIsOfAListedCode) {
  std::set<std::string> listed = ListedCodes();
  std::ifstream baseline(EnvironmentValueOfThisProcess("PYNFS_BASELINE"));
  std::string line;
  int entries = 0;
  while (std::getline(baseline, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::string code = line.substr(0, line.find(' '));
    EXPECT_TRUE(listed.contains(code))
        << "baseline.txt has an entry for " << code
        << ", which no guest asks for: add it to locking_tests.txt and a "
           "shard, or remove the entry";
    ++entries;
  }
  EXPECT_GT(entries, 0) << "no entry read from "
                        << EnvironmentValueOfThisProcess("PYNFS_BASELINE");
}

TEST(PynfsShardsTest, EachGuestIsGivenItsShardsCodes) {
  std::vector<std::string> shards =
      absl::StrSplit(EnvironmentValueOfThisProcess("PYNFS_SHARDS"), ';');
  std::vector<std::string> args =
      absl::StrSplit(EnvironmentValueOfThisProcess("PYNFS_SHARD_ARGS"), '\n');
  ASSERT_EQ(args.size(), shards.size());
  for (size_t i = 0; i < shards.size(); ++i) {
    // The word ends at the quote that closes the --cmdline argument, which
    // qemu_test passes in single quotes.
    EXPECT_TRUE(absl::StrContains(
        args[i], absl::StrCat("'dcfs_pynfs_codes=", shards[i], "'")))
        << "shard " << i << ": " << args[i];
  }
}

}  // namespace
}  // namespace dcfs
