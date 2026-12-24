// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Holds guest/xfstests.sh to russ's hang policy (2026-12-11, "One generous
// limit", whose per-test class russ made 2026-12-19, "Limit class, sizes
// kept"): no test or run of it has a time of its own, so the harness's limit
// is the only guard, and BUILD keeps no shard off remote execution for the
// time it takes. It names the test it starts in check's order. And the shard
// of a test is a hash of its name (guest/xfstests.shard.awk): every test is in
// one shard, and adding or removing a test moves no other. The guest's own
// busybox sh and its awk applet run the pieces. The environment names the
// files: XFSTESTS_SCRIPT, XFSTESTS_BUILD, XFSTESTS_SHARD_AWK and
// XFSTESTS_BUSYBOX.
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/spawn.h"
#include "test/qemu/test_environment_value.h"

namespace {

using ::dcfs::TestEnvironmentValue;

namespace fs = std::filesystem;

// The length of "\n}\n", which ends a shell function in the script.
constexpr size_t kFunctionEndLength = 3;
// The multiplier of Java's String.hashCode.
constexpr uint32_t kHashMultiplier = 31;
// The ids the shard tests spread over the shards (generic/001 to 800).
constexpr int kGenericTests = 800;
// The tests the Starlark hash is checked against (generic/001 to 400), and the
// index of generic/400 in the ids.
constexpr size_t kRemovedIndex = 399;
// The ids in front of the one that is not ASCII, and where the rest stops.
constexpr size_t kIdsBeforeBad = 120;
constexpr size_t kIdsKept = 200;
// The placeholders of the script's selection line that the test replaces.
constexpr std::string_view kSelectedPlaceholder = "/tmp/selected.txt";
constexpr std::string_view kShardListPlaceholder = "$SHARD_LIST";

std::string ReadFile(const std::string &path) {
  std::ifstream in(path);
  EXPECT_TRUE(in.is_open()) << "cannot read " << path;
  std::ostringstream out;
  out << in.rdbuf();
  return out.str();
}

TEST(XfstestsHangPolicyTest, NoTimeOfItsOwn) {
  std::string script = ReadFile(TestEnvironmentValue("XFSTESTS_SCRIPT"));
  for (std::string_view timer :
       {"read -r -t", "LIMIT", "xfstests_timeout", "xfstests_budget"}) {
    EXPECT_FALSE(absl::StrContains(script, timer)) << timer;
  }
  EXPECT_THAT(script, testing::HasSubstr("hang suspected in"));
  EXPECT_FALSE(absl::StrContains(
      ReadFile(TestEnvironmentValue("XFSTESTS_BUILD")), "_XFSTESTS_NO_REMOTE"));
}

class GuestToolsTest : public testing::Test {
 protected:
  void SetUp() override {
    work_ = fs::path(TestEnvironmentValue("TEST_TMPDIR")) / "guest";
    fs::create_directories(work_);
    // What the guest runs.
    for (std::string_view applet :
         {"sh", "dirname", "readlink", "basename", "sort", "uniq", "head"}) {
      fs::create_symlink(fs::absolute(TestEnvironmentValue("XFSTESTS_BUSYBOX")),
                         work_ / applet);
    }
    // The guest's awk is busybox's applet (guest/lib.sh GUEST_COMMANDS), not
    // gawk: a gawk-only construct in a script must fail here as it fails there.
    ReplaceAwk(R"(exec "$BUSYBOX" awk "$@")");
  }

  // Makes the guest's awk `body`, a shell command line that runs the real one
  // (busybox's applet) as `"$BUSYBOX" awk "$@"`, in place of the plain wrapper.
  void ReplaceAwk(const std::string &body) {
    std::ofstream(work_ / "awk")
        << "#!" << (work_ / "sh").string() << "\nBUSYBOX="
        << fs::absolute(TestEnvironmentValue("XFSTESTS_BUSYBOX")).string()
        << "\n"
        << body << "\n";
    fs::permissions(work_ / "awk", fs::perms::owner_all);
  }

  void TearDown() override { fs::remove_all(work_); }

  // What `commands` print on the standard output, run by the guest's sh with
  // nothing but the guest's tools; `status` is theirs.
  std::string Run(const std::string &commands, int *status = nullptr) {
    // The busybox shell runs its own awk applet for the name before it looks
    // at the PATH, so the wrapper that runs the applet (and that a test
    // replaces) is named by a function.
    std::ofstream(work_ / "run.sh")
        << "awk() { " << (work_ / "awk").string() << " \"$@\"; }\n"
        << commands << "\n";
    // The guest's tools are all there is of a PATH.
    std::vector<std::pair<std::string, std::string>> environment = {
        {"PATH", work_.string()}};
    std::vector<std::string> argv = {(work_ / "sh").string(),
                                     (work_ / "run.sh").string()};
    absl::StatusOr<dcfs::SpawnResult> result =
        dcfs::Spawn(argv[0], argv,
                    {.capture = dcfs::SpawnCapture::kStdout,
                     .environment = environment,
                     .replace_environment = true});
    if (!result.ok()) {
      ADD_FAILURE() << result.status();
      return "";
    }
    if (status != nullptr) *status = result->wait_status;
    return result->output;
  }

  fs::path work_;
};

// The two ordering functions of the script, run as the guest runs them.
std::string ScriptFunctions() {
  std::string script = ReadFile(TestEnvironmentValue("XFSTESTS_SCRIPT"));
  std::string functions;
  for (std::string_view name :
       {"xfstests_check_order() {", "xfstests_after() {", "started() {"}) {
    size_t begin = script.find(absl::StrCat("\n", name));
    size_t end = script.find("\n}\n", begin);
    functions += script.substr(begin, end + kFunctionEndLength - begin);
  }
  return functions;
}

class XfstestsStartedTest : public GuestToolsTest {};

// The awk these tests run is the guest's, busybox's applet: a construct only
// gawk has (strtonum) fails here as it fails in the guest, instead of passing
// under another awk.
TEST_F(XfstestsStartedTest, TheAwkIsTheGuestsNotGawk) {
  // The wrapper works: the applet runs a program and prints its result.
  EXPECT_EQ(Run("awk 'BEGIN { print 1 }'"), "1\n");
  // busybox's awk refuses the gawk-only call rather than computing it.
  EXPECT_EQ(Run("awk 'BEGIN { print strtonum(\"0x10\") }' 2>&1"),
            "awk: cmd. line:1: Call to undefined function\n");
}

// check sorts its tests numerically: a batch given out of order, as
// xfstests_run= can, is run (and named as started) in that order.
TEST_F(XfstestsStartedTest, CheckRunsABatchInNumericOrder) {
  EXPECT_EQ(Run(ScriptFunctions() +
                "xfstests_check_order generic/010 generic/002 generic/007 "
                "generic/002"),
            "generic/002\ngeneric/007\ngeneric/010\n");
}

// A result gives its test's turn up with all before it: a test check skipped
// is not named after a later one has a result.
TEST_F(XfstestsStartedTest, AResultEndsEveryTurnUpToItsOwn) {
  std::string call =
      ScriptFunctions() + "p='generic/002\ngeneric/007\ngeneric/010'\n";
  EXPECT_EQ(Run(call + "xfstests_after \"$p\" generic/002"),
            "generic/007\ngeneric/010\n");
  EXPECT_EQ(Run(call + "xfstests_after \"$p\" generic/010"), "");
  EXPECT_EQ(Run(call + "xfstests_after \"$p\" generic/007"), "generic/010\n");
}

// Java's String.hashCode over the bytes: what the guest's awk must agree with.
uint32_t Hash(const std::string &name) {
  uint32_t h = 0;
  for (char character : name) {
    h = (h * kHashMultiplier) + static_cast<unsigned char>(character);
  }
  return h;
}

// BUILD's count of the gate shards (XFSTESTS_SHARDS), from which every
// target's command line is made; 0 if BUILD does not hand it over, so that
// the test fails and does not crash.
int ShardCount() {
  int count = 0;
  return absl::SimpleAtoi(TestEnvironmentValue("XFSTESTS_SHARD_COUNT"), &count)
             ? count
             : 0;
}

class XfstestsShardTest : public GuestToolsTest {
 protected:
  void SetUp() override {
    GuestToolsTest::SetUp();
    ASSERT_GT(ShardCount(), 0) << "BUILD sets no XFSTESTS_SHARD_COUNT";
    for (int i = 1; i <= kGenericTests; ++i) {
      ids_.push_back(absl::StrFormat("generic/%03d", i));
    }
  }

  // The ids of `ids` in shard n of k (`by` is the set: "slow" keeps order).
  std::string Shard(const std::vector<std::string> &ids, int n, int k,
                    const std::string &by = "", int *status = nullptr) {
    std::ofstream(work_ / "ids") << absl::StrJoin(ids, "\n") << "\n";
    return Run(
        absl::StrCat(
            "awk -v n=", n, " -v k=", k, " -v by='", by, "' -f ",
            fs::absolute(TestEnvironmentValue("XFSTESTS_SHARD_AWK")).string(),
            " <", (work_ / "ids").string()),
        status);
  }

  // The shard of each id, by running every shard of k over the ids.
  absl::btree_map<std::string, int> Shards(const std::vector<std::string> &ids,
                                           int k) {
    absl::btree_map<std::string, int> shards;
    for (int n = 1; n <= k; ++n) {
      for (std::string_view id :
           absl::StrSplit(Shard(ids, n, k), '\n', absl::SkipEmpty())) {
        EXPECT_TRUE(shards.emplace(std::string(id), n).second)
            << id << " is in two shards";
      }
    }
    return shards;
  }

  std::vector<std::string> ids_;
};

TEST_F(XfstestsShardTest, EachTestIsInOneShardByItsHash) {
  auto shards = Shards(ids_, ShardCount());
  ASSERT_EQ(shards.size(), ids_.size());
  auto count = static_cast<size_t>(ShardCount());
  std::vector<int> sizes(count + 1);
  for (const auto &[id, shard] : shards) {
    EXPECT_EQ(static_cast<size_t>(shard), (Hash(id) % count) + 1) << id;
    ++sizes[static_cast<size_t>(shard)];
  }
  for (size_t n = 1; n <= count; ++n) {
    EXPECT_GE(sizes[n], 30) << "shard " << n;
    EXPECT_LE(sizes[n], 50) << "shard " << n;
  }
}

TEST_F(XfstestsShardTest, PinnedShards) {
  auto shards = Shards(ids_, ShardCount());
  ASSERT_EQ(ShardCount(), 23);
  EXPECT_EQ(shards.at("generic/001"), 6);
  EXPECT_EQ(shards.at("generic/130"), 1);
  EXPECT_EQ(shards.at("generic/364"), 19);
  EXPECT_EQ(shards.at("generic/800"), 11);
}

// The count is prime. h = 31 * h + byte makes the hashes of two ids that
// differ in a few digits differ by a product of small numbers (generic/611 and
// generic/251 by 3720 = 60 * 62), so they share a shard for every count that
// divides it (20, 24, 30, 40, 60); a prime count shares one only where the
// hashes differ by a multiple of the prime itself. The long tests, which run
// 600 to 760 s each on btrfs, then do not meet in one shard.
TEST_F(XfstestsShardTest, TheCountIsPrime) {
  int k = ShardCount();
  ASSERT_GT(k, 1);
  for (int d = 2; d * d <= k; ++d) {
    EXPECT_NE(k % d, 0) << k << " is " << d << " times more";
  }
}

TEST_F(XfstestsShardTest, TheLongTestsAreInDifferentShards) {
  auto shards = Shards(ids_, ShardCount());
  absl::btree_set<int> long_ones = {shards.at("generic/585"),
                                    shards.at("generic/611"),
                                    shards.at("generic/251")};
  EXPECT_EQ(long_ones.size(), 3) << "generic/585, 611 and 251 share a shard";
}

// BUILD picks the shard that gets a second CPU (generic/650's) with the same
// hash in Starlark (xfstests.bzl): its answers for 400 ids are in
// XFSTESTS_STARLARK_SHARDS as "id=shard" words.
TEST_F(XfstestsShardTest, TheStarlarkHashAgreesWithTheAwk) {
  std::string words = TestEnvironmentValue("XFSTESTS_STARLARK_SHARDS");
  ASSERT_FALSE(words.empty());
  auto shards = Shards(ids_, ShardCount());
  int seen = 0;
  for (std::string_view word : absl::StrSplit(words, ' ', absl::SkipEmpty())) {
    size_t eq = word.find('=');
    ASSERT_NE(eq, std::string_view::npos) << word;
    std::string id(word.substr(0, eq));
    int expected = 0;
    ASSERT_TRUE(absl::SimpleAtoi(word.substr(eq + 1), &expected)) << word;
    EXPECT_EQ(shards.at(id), expected) << id;
    ++seen;
  }
  EXPECT_EQ(seen, 400);
}

TEST_F(XfstestsShardTest, AddingOrRemovingATestMovesNoOtherTest) {
  auto base = Shards(ids_, ShardCount());
  std::vector<std::string> fewer = ids_;
  fewer.erase(fewer.begin() + kRemovedIndex);  // generic/400
  auto expected_fewer = base;
  expected_fewer.erase("generic/400");
  EXPECT_EQ(Shards(fewer, ShardCount()), expected_fewer);
  std::vector<std::string> more = ids_;
  more.emplace_back("generic/801");
  auto got = Shards(more, ShardCount());
  EXPECT_EQ(got.at("generic/801"), 12);
  got.erase("generic/801");
  EXPECT_EQ(got, base);
}

// A byte outside 32 to 126 would be hashed as another byte (or by characters,
// not bytes, in a UTF-8 locale); the id is refused, and a refusal prints
// nothing, however many ids of the asked shard came before the bad one: a
// shortened shard would pass the gate on what is left.
TEST_F(XfstestsShardTest, AnIdThatIsNotAsciiIsRefusedWholesale) {
  for (std::string_view bad : {"generic/12\xc3\xa9", "generic/12\x01"}) {
    std::vector<std::string> ids(ids_.begin(), ids_.begin() + kIdsBeforeBad);
    ids.emplace_back(bad);
    ids.insert(ids.end(), ids_.begin() + kIdsBeforeBad + 1,
               ids_.begin() + kIdsKept);
    // Shard 6 holds ids of the 120 before the bad one (generic/001 is in it).
    ASSERT_THAT(Shard(std::vector<std::string>(ids.begin(),
                                               ids.begin() + kIdsBeforeBad),
                      6, ShardCount()),
                testing::Not(testing::IsEmpty()));
    int status = 0;
    EXPECT_EQ(Shard(ids, 6, ShardCount(), "", &status), "") << bad;
    EXPECT_NE(status, 0) << bad;
  }
}

// The script's selection step fails the run when the awk refuses: the line of
// xfstests.sh that cuts the shard is run with a bad id in the list.
TEST_F(XfstestsShardTest, TheScriptFailsTheRunWhenTheAwkRefuses) {
  std::string script = ReadFile(TestEnvironmentValue("XFSTESTS_SCRIPT"));
  size_t at = script.find("-f \"$LISTS/xfstests.shard.awk\"");
  ASSERT_NE(at, std::string::npos);
  size_t begin = script.rfind('\n', at) + 1;
  std::string line = script.substr(begin, script.find('\n', at) - begin);
  fs::path selected = work_ / "selected.txt";
  line.replace(line.find(kSelectedPlaceholder), kSelectedPlaceholder.size(),
               selected.string());
  line.replace(line.find(kShardListPlaceholder), kShardListPlaceholder.size(),
               (work_ / "shard.txt").string());
  std::ofstream(selected) << "generic/001\ngeneric/00\xc3\xa9\ngeneric/002\n";
  int status = 0;
  std::string out = Run(
      absl::StrCat(
          "fail() { echo \"FAIL $1\"; FAILED=1; }\nFAILED=0\nSET=\n",
          "cmdline_word() { case $1 in xfstests_shard) echo 1;; *) echo 20;; "
          "esac; }\n",
          "LISTS=",
          fs::absolute(TestEnvironmentValue("XFSTESTS_SHARD_AWK"))
              .parent_path()
              .string(),
          "\n", line, "\necho not reached\n"),
      &status);
  EXPECT_THAT(out, testing::StartsWith("FAIL xfstests-shard"));
  EXPECT_THAT(out, testing::Not(testing::HasSubstr("not reached")));
  EXPECT_NE(status, 0);
}

// Whether the gate is on, as the script decides it from the command line: the
// block of the script that reads the words, run by the guest's sh. A list
// named by xfstests_run= has no gate unless xfstests_gate=1 asks for it (what
// makes the verdict of xfstests_ext_generic_192_test_* xfstests' own), a full
// shard always has it, and xfstests_native=1 takes it away.
TEST_F(XfstestsShardTest, TheGateIsOnForAShardAndForAListThatAsksForIt) {
  fs::create_symlink(fs::absolute(TestEnvironmentValue("XFSTESTS_BUSYBOX")),
                     work_ / "tr");
  std::string script = ReadFile(TestEnvironmentValue("XFSTESTS_SCRIPT"));
  size_t words_begin = script.find("\nRUN_ONLY=");
  size_t words_end = script.find("\nBATCH=", words_begin);
  size_t block_begin = script.find("\nif [ -n \"$RUN_ONLY\" ]; then");
  size_t block_end = script.find("\nTOTAL=", block_begin);
  ASSERT_NE(words_begin, std::string::npos);
  ASSERT_NE(words_end, std::string::npos);
  ASSERT_NE(block_begin, std::string::npos);
  ASSERT_NE(block_end, std::string::npos);
  std::string block = absl::StrReplaceAll(
      script.substr(block_begin, block_end - block_begin),
      {{kSelectedPlaceholder, (work_ / "selected.txt").string()}});
  auto gate = [&](const std::string &cmdline) {
    return Run(absl::StrCat(
        "fail() { echo \"FAIL $1\"; FAILED=1; }\nFAILED=0\nSET=\n",
        "printf 'generic/001\\ngeneric/002\\n' >",
        (work_ / "selected.txt").string(), "\n",
        "SHARD_LIST=", (work_ / "shard.txt").string(), "\nNOTRUN=\nLISTS=",
        fs::absolute(TestEnvironmentValue("XFSTESTS_SHARD_AWK"))
            .parent_path()
            .string(),
        "\ncmdline_word() { for w in ", cmdline,
        "; do case $w in $1=*) echo ${w#*=};; esac; done; }\n",
        script.substr(words_begin, words_end - words_begin), "\n", block,
        "\n[ \"$GATE\" = 1 ] && echo gate-on || echo gate-off\n"));
  };
  std::string shard = "xfstests_shard=1 xfstests_shards=2";
  EXPECT_EQ(gate("xfstests_run=generic/192 xfstests_gate=1"), "gate-on\n");
  EXPECT_EQ(gate("xfstests_run=generic/192"), "gate-off\n");
  EXPECT_EQ(gate("xfstests_run=generic/192 xfstests_gate=0"), "gate-off\n");
  EXPECT_EQ(gate("xfstests_run=generic/192 xfstests_native=1 xfstests_gate=1"),
            "gate-off\n");
  EXPECT_EQ(gate(shard), "gate-on\n");
  EXPECT_EQ(gate(absl::StrCat(shard, " xfstests_native=1")), "gate-off\n");
}

// A listed "not run" test with a good reason is left out of a shard, and
// with only=1 it is the only kind kept; a test moves between no two shards.
TEST_F(XfstestsShardTest, AGoodNotRunTestIsSkippedOrIsTheOnlyKindKept) {
  std::ofstream(work_ / "notrun")
      << "# a comment\n"
      << "generic/001 Reflink not supported by scratch filesystem type: fuse\n"
      << "generic/002 src/godown executable not found\n"
      << "generic/003 fuse does not support freezing\n";
  std::ofstream(work_ / "good") << "# why\n\n^Reflink not supported\n"
                                << "^fuse does not \n";
  std::ofstream(work_ / "ids")
      << "generic/001\ngeneric/002\ngeneric/003\ngeneric/004\n";
  auto run = [&](std::string_view flags) {
    return Run(absl::StrCat(
        "awk -v n=1 -v k=1 -v notrun=", (work_ / "notrun").string(),
        " -v good=", (work_ / "good").string(), " ", flags, " -f ",
        fs::absolute(TestEnvironmentValue("XFSTESTS_SHARD_AWK")).string(), " <",
        (work_ / "ids").string()));
  };
  EXPECT_EQ(run(""), "generic/002\ngeneric/004\n");
  EXPECT_EQ(run("-v only=1"), "generic/001\ngeneric/003\n");
  // The slow set keeps its positions: nothing is skipped there.
  EXPECT_EQ(run("-v by=slow"),
            "generic/001\ngeneric/002\ngeneric/003\ngeneric/004\n");
  // With no lists named, as before.
  EXPECT_EQ(Shard({"generic/001", "generic/002"}, 1, 1),
            "generic/001\ngeneric/002\n");
}

// A heavy test (-v heavy=ID,ID) is in no shard and is the whole of the guest
// that names it (-v one=ID); the others stay in the shards they had.
TEST_F(XfstestsShardTest, AHeavyTestRunsAloneAndInNoShard) {
  int k = ShardCount();
  std::string heavy = "generic/003,generic/007";
  auto shards = [&](std::string_view flags) {
    absl::btree_map<std::string, int> found;
    for (int n = 1; n <= k; ++n) {
      std::string out = Run(absl::StrCat(
          "awk -v n=", n, " -v k=", k, " ", flags, " -f ",
          fs::absolute(TestEnvironmentValue("XFSTESTS_SHARD_AWK")).string(),
          " <", (work_ / "ids").string()));
      for (std::string_view id : absl::StrSplit(out, '\n', absl::SkipEmpty())) {
        EXPECT_TRUE(found.emplace(std::string(id), n).second) << id;
      }
    }
    return found;
  };
  std::ofstream(work_ / "ids") << absl::StrJoin(ids_, "\n") << "\n";
  absl::btree_map<std::string, int> all = shards("");
  absl::btree_map<std::string, int> light = shards("-v heavy=" + heavy);
  EXPECT_EQ(light.count("generic/003"), 0u);
  EXPECT_EQ(light.count("generic/007"), 0u);
  all.erase("generic/003");
  all.erase("generic/007");
  EXPECT_EQ(light, all);
  auto one = [&](std::string_view id, std::string_view more, int *status) {
    return Run(
        absl::StrCat(
            "awk -v heavy=", heavy, " -v one=", id, " ", more, " -f ",
            fs::absolute(TestEnvironmentValue("XFSTESTS_SHARD_AWK")).string(),
            " <", (work_ / "ids").string()),
        status);
  };
  int status = 0;
  EXPECT_EQ(one("generic/007", "", &status), "generic/007\n");
  EXPECT_EQ(status, 0);
  // An id that is not heavy, or is not among the selected tests, is refused:
  // a guest that ran nothing must not pass.
  EXPECT_EQ(one("generic/004", "", &status), "");
  EXPECT_NE(status, 0);
  EXPECT_EQ(one("generic/999", "-v heavy=generic/999", &status), "");
  EXPECT_NE(status, 0);
  // The "not run" guests (only=1) take no notice of it.
  EXPECT_EQ(shards("-v only=1 -v heavy=" + heavy).size(), ids_.size());
  // The slow set leaves the heavy tests out and keeps every other position:
  // its shards pair the test at position n with the one at n + k, and a
  // test that has a guest of its own must not move another.
  absl::btree_map<std::string, int> slow = shards("-v by=slow");
  absl::btree_map<std::string, int> slow_light =
      shards("-v by=slow -v heavy=" + heavy);
  EXPECT_EQ(slow_light.count("generic/003"), 0u);
  EXPECT_EQ(slow_light.count("generic/007"), 0u);
  slow.erase("generic/003");
  slow.erase("generic/007");
  EXPECT_EQ(slow_light, slow);
  // And it is the whole of the slow set's guest of its own.
  EXPECT_EQ(one("generic/007", "-v by=slow", &status), "generic/007\n");
  EXPECT_EQ(status, 0);
}

// The heavy ids of BUILD (XFSTESTS_HEAVY) are what the shards are told.
TEST_F(XfstestsShardTest, TheShardsAreToldTheHeavyTestsOfTheBuild) {
  std::string heavy = TestEnvironmentValue("XFSTESTS_HEAVY");
  ASSERT_FALSE(heavy.empty());
  std::string script = ReadFile(TestEnvironmentValue("XFSTESTS_SCRIPT"));
  EXPECT_TRUE(absl::StrContains(script,
                                "-v heavy=\"$(cmdline_word xfstests_heavy)\" "
                                "-v one=\"$(cmdline_word xfstests_one)\""));
  // Each shard's command line names them, and the native shards', which
  // keep every test, do not.
  EXPECT_TRUE(absl::StrContains(TestEnvironmentValue("XFSTESTS_SHARD_CMDLINE"),
                                absl::StrCat("xfstests_heavy=", heavy)));
  EXPECT_TRUE(
      absl::StrContains(TestEnvironmentValue("XFSTESTS_NATIVE_SHARD_CMDLINE"),
                        "xfstests_native=1"));
  EXPECT_FALSE(absl::StrContains(
      TestEnvironmentValue("XFSTESTS_NATIVE_SHARD_CMDLINE"), "xfstests_heavy"));
  // Each has a guest of its own on every file system, but where BUILD says
  // it is absent: a heavy test with no guest would run nowhere.
  std::vector<std::string> targets =
      absl::StrSplit(TestEnvironmentValue("XFSTESTS_ONE_CASE_TARGETS"), ' ',
                     absl::SkipEmpty());
  std::vector<std::string> absent = absl::StrSplit(
      TestEnvironmentValue("XFSTESTS_HEAVY_ABSENT"), ' ', absl::SkipEmpty());
  // One that a landing runs on ext4 without a journal has a guest on ext4
  // with one besides, at night; no other has.
  std::vector<std::string> moved = absl::StrSplit(
      TestEnvironmentValue("XFSTESTS_HEAVY_MOVED"), ' ', absl::SkipEmpty());
  size_t expected = 0;
  for (std::string_view id : absl::StrSplit(heavy, ',')) {
    ASSERT_TRUE(absl::StartsWith(id, "generic/")) << id;
    for (std::string_view fstype : {"ext4", "ext4_journal", "xfs", "btrfs"}) {
      std::string target = absl::StrCat(
          "xfstests_", absl::StrReplaceAll(id, {{"/", "_"}}), "_test_", fstype);
      bool is_absent =
          fstype == "ext4_journal"
              ? !absl::c_linear_search(moved, id)
              : absl::c_linear_search(absent, absl::StrCat(id, ":", fstype));
      EXPECT_NE(absl::c_linear_search(targets, target), is_absent) << target;
      if (!is_absent) ++expected;
    }
  }
  EXPECT_EQ(targets.size(), expected) << "a guest of a test that is not heavy";
}

// generic/551 (aio direct-I/O stress) takes minutes on every file system
// (1,457 s of btrfs's shard 21): it has a guest of its own and is in no shard.
TEST_F(XfstestsShardTest, TheAioStressCaseHasAGuestOfItsOwn) {
  std::string heavy = TestEnvironmentValue("XFSTESTS_HEAVY");
  ASSERT_FALSE(heavy.empty());
  std::vector<std::string> ids = absl::StrSplit(heavy, ',', absl::SkipEmpty());
  EXPECT_TRUE(absl::c_linear_search(ids, "generic/551"));
}

// The slow cases that have a guest of their own on the UML kernel
// (XFSTESTS_UML_OWN) are what the slow shards are told to leave out, and each
// has the QEMU row-bearer and the `_uml` guest on every file system.
TEST_F(XfstestsShardTest, TheSlowShardsAreToldTheUmlOwnCases) {
  std::string own = TestEnvironmentValue("XFSTESTS_UML_OWN");
  ASSERT_FALSE(own.empty());
  EXPECT_TRUE(
      absl::StrContains(TestEnvironmentValue("XFSTESTS_SLOW_SHARD_CMDLINE"),
                        absl::StrCat("xfstests_heavy=", own)));
  std::vector<std::string> targets = absl::StrSplit(
      TestEnvironmentValue("XFSTESTS_UML_OWN_TARGETS"), ' ', absl::SkipEmpty());
  size_t expected = 0;
  for (std::string_view id : absl::StrSplit(own, ',')) {
    ASSERT_TRUE(absl::StartsWith(id, "generic/")) << id;
    for (std::string_view fstype : {"ext4", "xfs", "btrfs"}) {
      std::string target =
          absl::StrCat("xfstests_slow_", absl::StrReplaceAll(id, {{"/", "_"}}),
                       "_test_", fstype);
      EXPECT_TRUE(absl::c_linear_search(targets, target)) << target;
      EXPECT_TRUE(absl::c_linear_search(targets, target + "_uml")) << target;
      expected += 2;
    }
  }
  EXPECT_EQ(targets.size(), expected) << "a guest of a case that is not own";
}

// The QEMU target of an own case is the row-bearer of test_needs.txt, not a
// way to run it: the case cannot finish in a QEMU guest, so a by-name run of
// that target must fail at once (Bazel: incompatible with the platform), and
// a wildcard skips it. The UML guest stays as it was.
TEST_F(XfstestsShardTest, TheQemuRowBearerOfAnOwnCaseIsNeverRunnable) {
  // The row-bearer's constraint is the incompatible platform with no
  // condition at all (a tuple, not a select: qemu_test's uml_only). The
  // guest's own constraints are not it; Bazel shows a list that is a select
  // as an unconditional one, which is the form the UML guest must not have.
  std::string never = "(\"@@platforms//:incompatible\",)";
  std::string always =
      "select({Label(\"//conditions:default\"): " + never + "})";
  std::string qemu = TestEnvironmentValue("XFSTESTS_UML_OWN_QEMU_COMPATIBLE");
  std::string uml = TestEnvironmentValue("XFSTESTS_UML_OWN_UML_COMPATIBLE");
  EXPECT_EQ(qemu, never);
  EXPECT_NE(uml, never) << uml;
  EXPECT_FALSE(absl::StrContains(uml, always)) << uml;
}

// The cases measured over 120 s of a shard on some file system (cached
// results at main c30e70b5a, 2026-12-14) have a guest of their own:
// generic/616 (761 to 1,731 s), 208 (about 203 s), 112 (130 to 186 s), 617
// (141 to 177 s) and 323 (122 to 123 s).
TEST_F(XfstestsShardTest, TheCasesOverTwoMinutesHaveAGuestOfTheirOwn) {
  std::string heavy = TestEnvironmentValue("XFSTESTS_HEAVY");
  ASSERT_FALSE(heavy.empty());
  std::vector<std::string> ids = absl::StrSplit(heavy, ',', absl::SkipEmpty());
  for (std::string_view id : {"generic/112", "generic/208", "generic/323",
                              "generic/616", "generic/617"}) {
    EXPECT_TRUE(absl::c_linear_search(ids, id)) << id;
  }
}

// A reason listed once for each environment (`qemu: R1 || uml: R2`) is judged
// by the guest's own: generic/001 is skipped where dax is the reason and kept
// where the huge page size is; a line that does not start with a prefix is one
// reason, and an alternative with no prefix is no environment's.
TEST_F(XfstestsShardTest, TheReasonOfTheGuestsOwnEnvironmentDecidesTheSkip) {
  std::ofstream(work_ / "notrun")
      << "generic/001 qemu: dax failed || uml: no huge page size\n"
      << "generic/002 qemu: no huge page size || uml: dax failed\n"
      << "generic/003 dax failed || no huge page size\n"
      << "generic/004 qemu: dax failed || no huge page size\n";
  std::ofstream(work_ / "good") << "^dax failed$\n";
  std::ofstream(work_ / "ids")
      << "generic/001\ngeneric/002\ngeneric/003\ngeneric/004\ngeneric/005\n";
  auto run = [&](std::string_view cpu, std::string_view flags) {
    std::ofstream(work_ / "cpuinfo") << "vendor_id\t: " << cpu << "\n";
    return Run(absl::StrCat(
        "awk -v n=1 -v k=1 -v notrun=", (work_ / "notrun").string(),
        " -v good=", (work_ / "good").string(),
        " -v cpuinfo=", (work_ / "cpuinfo").string(), " ", flags, " -f ",
        fs::absolute(TestEnvironmentValue("XFSTESTS_SHARD_AWK")).string(), " <",
        (work_ / "ids").string()));
  };
  EXPECT_EQ(run("GenuineIntel", ""), "generic/002\ngeneric/003\ngeneric/005\n");
  EXPECT_EQ(run("GenuineIntel", "-v only=1"), "generic/001\ngeneric/004\n");
  EXPECT_EQ(run("User Mode Linux", ""),
            "generic/001\ngeneric/003\ngeneric/004\ngeneric/005\n");
  EXPECT_EQ(run("User Mode Linux", "-v only=1"), "generic/002\n");
}

// The slow set keeps its cost order: positions n, n + k, n + 2k, ...
TEST_F(XfstestsShardTest, TheSlowSetTakesEveryKthLine) {
  EXPECT_EQ(Shard({"a", "b", "c", "d", "e"}, 2, 2, "slow"), "b\nd\n");
  EXPECT_EQ(Shard({"a", "b", "c", "d", "e"}, 1, 2, "slow"), "a\nc\ne\n");
}

// Which line a hang would read as: a test, or check finishing once every
// pending test has had its result.
TEST_F(XfstestsStartedTest, NothingPendingIsCheckFinishing) {
  EXPECT_THAT(
      Run(ScriptFunctions() + "started 'generic/007\ngeneric/010'"),
      testing::StartsWith("xfstests: generic/007 started (hang suspected in "
                          "generic/007 if"));
  EXPECT_THAT(Run(ScriptFunctions() + "started ''"),
              testing::StartsWith("xfstests: check finishing (hang suspected "
                                  "in check's exit"));
}

// check's startup, before any test is named, has a line of its own in the
// script (the run is not exercised here: the guest runs it).
TEST(XfstestsHangPolicyTest, CheckStartingIsLoggedBeforeAnyTestIsNamed) {
  std::string script = ReadFile(TestEnvironmentValue("XFSTESTS_SCRIPT"));
  size_t starting = script.find("xfstests: check starting (hang");
  size_t first = script.find("started \"$rb_pending\"");
  ASSERT_NE(starting, std::string::npos);
  ASSERT_NE(first, std::string::npos);
  EXPECT_LT(starting, first);
}

// check that prints nothing and exits has begun no test: the first test is
// named only after the line that says check is done has been ruled out.
TEST(XfstestsHangPolicyTest, NoTestIsNamedAfterCheckIsDone) {
  std::string script = ReadFile(TestEnvironmentValue("XFSTESTS_SCRIPT"));
  size_t done = script.find("xfstests-check-done*) break ;;");
  size_t first = script.find("rb_began\" = 0 ] && started");
  ASSERT_NE(done, std::string::npos);
  ASSERT_NE(first, std::string::npos);
  EXPECT_LT(done, first);
}

// The gate (guest/xfstests_lib.sh: xfstests_gate) over canned results and
// lists, as the guest's sh and awk applet run it. XFSTESTS_LIB is guest/lib.sh
// and XFSTESTS_GATE_LIB guest/xfstests_lib.sh.
class XfstestsGateTest : public GuestToolsTest {
 protected:
  void SetUp() override {
    GuestToolsTest::SetUp();
    for (std::string_view applet : {"cat", "cut", "grep", "sed", "tr", "wc"}) {
      fs::create_symlink(fs::absolute(TestEnvironmentValue("XFSTESTS_BUSYBOX")),
                         work_ / applet);
    }
  }

  // Writes `content` to the fixture `name` and returns its path.
  std::string Fixture(const std::string &name, const std::string &content) {
    std::ofstream(work_ / name) << content;
    return (work_ / name).string();
  }

  // What the gate prints (its verdict line, and "rc=<status>") for a shard of
  // the tests `shard` (one id a line) with `results` ("id status seconds
  // [reason]" lines), the expected failures `expected` and the not-run
  // reasons `notrun`, on the machine whose /proc/cpuinfo is `cpuinfo`. An empty
  // list file name is a file that is not there.
  std::string Gate(const std::string &results, const std::string &expected,
                   const std::string &shard, const std::string &notrun,
                   const std::string &cpuinfo = "vendor_id\t: GenuineIntel\n") {
    std::string results_file = Fixture("results", results);
    std::string expected_file = expected.empty()
                                    ? (work_ / "no_such_list").string()
                                    : Fixture("expected", expected);
    std::string shard_file = Fixture("shard", shard);
    std::string notrun_file = Fixture("notrun", notrun);
    std::string cpuinfo_file = Fixture("cpuinfo", cpuinfo);
    return Run(absl::StrCat(
        "FAILED=0\n. ", TestEnvironmentValue("XFSTESTS_LIB"),
        " >/dev/null 2>&1 || true\n. ",
        TestEnvironmentValue("XFSTESTS_GATE_LIB"), "\nFAILED=0\nxfstests_gate ",
        results_file, " ", expected_file, " ", shard_file, " ", notrun_file,
        " ", cpuinfo_file, "\necho rc=$?"));
  }

  // What xfstests_lists_valid prints (its verdict line and "rc=<status>") for
  // the notrun list `notrun`, over a group list and a set that name
  // generic/001 only. An empty `excluded` is a file that is not there.
  std::string ListsValid(const std::string &notrun,
                         const std::string &excluded = "#\n") {
    std::string expected_file = Fixture("expected", "#\n");
    std::string excluded_file = excluded.empty()
                                    ? (work_ / "no_such_list").string()
                                    : Fixture("excluded", excluded);
    std::string group_file = Fixture("group", "generic/001 auto\n");
    std::string notrun_file = Fixture("notrun", notrun);
    std::string selected_file = Fixture("selected", "generic/001\n");
    return Run(absl::StrCat(
        "FAILED=0\n. ", TestEnvironmentValue("XFSTESTS_LIB"),
        " >/dev/null 2>&1 || true\n. ",
        TestEnvironmentValue("XFSTESTS_GATE_LIB"),
        "\nFAILED=0\nxfstests_lists_valid ", expected_file, " ", excluded_file,
        " ", group_file, " ", notrun_file, " ", selected_file, "\necho rc=$?"));
  }
};

// awk that cannot read a list says so, with a status of 2 and nothing on the
// standard output: the gate must not take that for a clean run.
TEST_F(XfstestsGateTest, AnAwkThatCannotReadAFileFailsTheGate) {
  std::string got = Gate("generic/001 pass 3\n", "", "generic/001\n", "#\n");
  EXPECT_THAT(got, testing::HasSubstr("TEST xfstests-expected-failures FAIL"));
  EXPECT_THAT(got, testing::HasSubstr("awk"));
  EXPECT_THAT(got, testing::HasSubstr("no_such_list"));
  EXPECT_THAT(got, testing::EndsWith("rc=1\n"));
}

// awk that prints a complaint and then succeeds (a warning is only a line on
// stderr).
TEST_F(XfstestsGateTest, AnythingAwkSaysOnStderrFailsTheGate) {
  ReplaceAwk(
      "echo 'awk: warning: something is wrong' >&2\n"
      "exec \"$BUSYBOX\" awk \"$@\"");
  std::string got = Gate("generic/001 pass 3\n", "#\n", "generic/001\n", "#\n");
  EXPECT_THAT(got, testing::HasSubstr("TEST xfstests-expected-failures FAIL"));
  EXPECT_THAT(got, testing::HasSubstr("something is wrong"));
  EXPECT_THAT(got, testing::EndsWith("rc=1\n"));
}

// awk that exits with a status and says nothing is a failure of awk too.
TEST_F(XfstestsGateTest, AnAwkThatExitsWithAStatusFailsTheGate) {
  ReplaceAwk("\"$BUSYBOX\" awk \"$@\"\nexit 3");
  std::string got = Gate("generic/001 pass 3\n", "#\n", "generic/001\n", "#\n");
  EXPECT_THAT(got, testing::HasSubstr("TEST xfstests-expected-failures FAIL"));
  EXPECT_THAT(got, testing::HasSubstr("awk failed"));
  EXPECT_THAT(got, testing::EndsWith("rc=1\n"));
}

// The same for the check of the list files: an awk that cannot read one is not
// a clean list.
TEST_F(XfstestsGateTest, AnAwkThatCannotReadAFileFailsTheListsCheck) {
  std::string got = ListsValid("generic/001 a reason\n", "");
  EXPECT_THAT(got, testing::HasSubstr("TEST xfstests-lists FAIL"));
  EXPECT_THAT(got, testing::HasSubstr("awk"));
  EXPECT_THAT(got, testing::HasSubstr("no_such_list"));
  EXPECT_THAT(got, testing::EndsWith("rc=1\n"));
}

// What the gate says of a shard of generic/009 alone, not run for `reason`,
// when the notrun list has `listed` for it, in a QEMU guest or (`uml`) a UML
// one (the machine's /proc/cpuinfo names it).
class XfstestsNotRunReasonTest : public XfstestsGateTest {
 protected:
  std::string Verdict(const std::string &listed, const std::string &reason,
                      bool uml = false) {
    return Gate(
        absl::StrCat("generic/009 notrun 1 ", reason, "\n"), "#\n",
        "generic/009\n", absl::StrCat("generic/009 ", listed, "\n"),
        uml ? "vendor_id\t: User Mode Linux\n" : "vendor_id\t: GenuineIntel\n");
  }

  // The check of the lists over the notrun line `listed` for generic/001.
  std::string Lists(const std::string &listed) {
    return ListsValid(absl::StrCat("generic/001 ", listed, "\n"));
  }
};

constexpr char kListedForBoth[] =
    "qemu: the dax mount failed || uml: no huge page";

// A reason that differs between the QEMU and UML guests is listed once for
// each, and the run of an environment gives its own.
TEST_F(XfstestsNotRunReasonTest, EachEnvironmentIsAcceptedWithItsOwnReason) {
  EXPECT_THAT(Verdict(kListedForBoth, "the dax mount failed"),
              testing::HasSubstr("expected-failures PASS"));
  EXPECT_THAT(Verdict(kListedForBoth, "no huge page", /*uml=*/true),
              testing::HasSubstr("expected-failures PASS"));
}

// The reason of the other environment is a change, as it was: generic/413
// under QEMU that stops at the huge page size has lost its dax probe.
TEST_F(XfstestsNotRunReasonTest, AnEnvironmentIsRefusedTheOthersReason) {
  EXPECT_THAT(Verdict(kListedForBoth, "no huge page"),
              testing::HasSubstr("not-run reason changed: generic/009"));
  EXPECT_THAT(Verdict(kListedForBoth, "the dax mount failed", /*uml=*/true),
              testing::HasSubstr("not-run reason changed: generic/009"));
}

TEST_F(XfstestsNotRunReasonTest, AReasonThatMatchesNeitherIsRefused) {
  EXPECT_THAT(Verdict(kListedForBoth, "some third reason"),
              testing::HasSubstr(
                  "not-run reason changed: generic/009 (was \"qemu: the dax "
                  "mount failed || uml: no huge page\", now \"some third "
                  "reason\")"));
}

// The environment's name is not part of a reason, and a part of a listed
// reason is not a reason.
TEST_F(XfstestsNotRunReasonTest, ThePrefixIsNotPartOfTheReason) {
  EXPECT_THAT(Verdict(kListedForBoth, "qemu: the dax mount failed"),
              testing::HasSubstr("not-run reason changed"));
  EXPECT_THAT(Verdict(kListedForBoth, "the dax mount", /*uml=*/false),
              testing::HasSubstr("not-run reason changed"));
}

// An environment's name inside a reason is the reason's: only a line that
// starts with one is listed per environment.
TEST_F(XfstestsNotRunReasonTest, OnlyALinesStartHasAPrefix) {
  EXPECT_THAT(Verdict("the qemu: probe failed", "the qemu: probe failed"),
              testing::HasSubstr("expected-failures PASS"));
  EXPECT_THAT(Verdict("the qemu: probe failed", "the probe failed"),
              testing::HasSubstr("not-run reason changed"));
}

// A reason with " || " in it and no prefix is one reason, as it was: the
// whole line is the reason, and its parts are not.
TEST_F(XfstestsNotRunReasonTest, AnUnprefixedReasonWithASeparatorIsOne) {
  EXPECT_THAT(Verdict("probe a failed || probe b failed",
                      "probe a failed || probe b failed"),
              testing::HasSubstr("expected-failures PASS"));
  EXPECT_THAT(Verdict("probe a failed || probe b failed", "probe a failed"),
              testing::HasSubstr("not-run reason changed"));
  EXPECT_THAT(Verdict("probe a failed || probe b failed", "probe b failed"),
              testing::HasSubstr("not-run reason changed"));
}

// A line with a prefix on some alternatives only is not split: what has none
// is no environment's reason (and the lists check refuses the line).
TEST_F(XfstestsNotRunReasonTest, AMixedLineGivesNoEnvironmentAReason) {
  EXPECT_THAT(
      Verdict("qemu: probe a failed || probe b failed", "probe b failed"),
      testing::HasSubstr("not-run reason changed"));
  EXPECT_THAT(Verdict("qemu: probe a failed || probe b failed",
                      "probe b failed", /*uml=*/true),
              testing::HasSubstr("not-run reason changed"));
}

TEST_F(XfstestsNotRunReasonTest, TheListsCheckRefusesAMixedLine) {
  EXPECT_THAT(Lists("qemu: probe a failed || probe b failed"),
              testing::HasSubstr("TEST xfstests-lists FAIL (mixed"));
  EXPECT_THAT(Lists(kListedForBoth),
              testing::HasSubstr("TEST xfstests-lists PASS"));
  EXPECT_THAT(Lists("probe a failed || qemu: probe b failed"),
              testing::HasSubstr("TEST xfstests-lists FAIL (mixed"));
  EXPECT_THAT(Lists("probe a failed || probe b failed"),
              testing::HasSubstr("TEST xfstests-lists PASS"));
}

// A single-case profile target boots the checking daemon and requires its
// counters on the command line (BUILD: dcfs_counters=required; cost_report
// fails a guest without them: cost_line_test).
TEST(XfstestsCounterScriptTest, TheProfileTargetsBootTheCheckingDaemon) {
  std::string build = ReadFile(TestEnvironmentValue("XFSTESTS_BUILD"));
  size_t target = build.find("name = \"xfstests_slow_%s_test_%s\"");
  ASSERT_NE(target, std::string::npos);
  std::string rule =
      build.substr(target, build.find("for test_id", target) - target);
  EXPECT_TRUE(absl::StrContains(rule, "checked_dcfs = True")) << rule;
  EXPECT_TRUE(absl::StrContains(rule, "dcfs_counters=required")) << rule;
}

}  // namespace
