// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of .github/ci/trim-disk-cache.sh (TRIM_SH): over a disk cache
// whose entries have known sizes and mtimes, the least recently used files go
// first until the cache fits the limit, Bazel's own order
// (DiskCacheGarbageCollector: oldest mtime first, ties by path); a cache under
// the limit, an empty one and a missing one are left alone; the bound is the
// blocks the files occupy. CI's disk cache grew to 8.30 GB compressed (run
// 40418654162) because the flag that trims it only acts while Bazel idles.
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

namespace fs = std::filesystem;

using ::absl_testing::IsOk;

// Seconds from the epoch of 2026-01-01 00:00:00 UTC.
constexpr int64_t kJan1 = 1767225600;
constexpr int64_t kDay = 86400;
constexpr int64_t kNoon = 43200;
// Two nanosecond parts of one second, the second the later.
// The size of an entry in units, the limit of the over-limit test (four
// entries are 40 units), an entry far over any limit, the count of 1-byte
// files of the blocks test, and the bytes of the smallest unit.
constexpr int64_t kEntry = 10;
constexpr int64_t kOverLimit = 25;
constexpr int64_t kLargeEntry = 100;
constexpr int kSmallFiles = 5;
constexpr int64_t kBlockBytes = 512;
constexpr int64_t kEarlierNs = 100000000;
constexpr int64_t kLaterNs = 900000000;

class TrimDiskCacheTest : public ::testing::Test {
 protected:
  // The script bounds the blocks the files occupy (512-byte units), since a
  // restore needs that much disk, not the files' apparent sizes. `unit_` is
  // what a 1-byte file occupies on this file system (a block: 512 bytes or
  // more); the sizes and limits below count units, so that they mean the same
  // on any file system.
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(work_, ScriptNewDirectory("work"));
    std::string probe = absl::StrCat(work_, "/probe");
    ASSERT_THAT(ScriptWriteFile(probe, "x"), IsOk());
    ASSERT_OK_AND_ASSIGN(unit_, ScriptDiskBytes(probe));
    ASSERT_GE(unit_, kBlockBytes)
        << "a 1-byte file occupies " << unit_ << " bytes";
    fs::remove(probe);
  }

  // A file of `units` units under the cache at `mtime` (seconds from the
  // epoch), so that it occupies exactly units * unit_ bytes.
  void MakeEntry(std::string_view name, int64_t units, int64_t mtime) {
    std::string path = absl::StrCat(cache_, "/", name);
    ASSERT_THAT(ScriptWriteFile(path, std::string(units * unit_, 'x')), IsOk());
    ASSERT_THAT(ScriptSetModificationTime(path, mtime), IsOk());
  }

  void UseCache(std::string_view name) {
    cache_ = absl::StrCat(work_, "/", name);
    fs::create_directories(cache_);
  }

  // Runs the script over the cache with the limit in units.
  ScriptOutcome Trim(int64_t limit_units) {
    absl::StatusOr<ScriptOutcome> run =
        RunScript(ScriptPathFromEnv("TRIM_SH"),
                  {cache_, absl::StrCat(limit_units * unit_)});
    EXPECT_THAT(run, ::absl_testing::IsOk());
    EXPECT_EQ(run->exit_code, 0) << run->output;
    return *run;
  }

  void ExpectPresent(std::string_view name) {
    EXPECT_TRUE(fs::exists(absl::StrCat(cache_, "/", name)))
        << name << " was deleted";
  }

  void ExpectAbsent(std::string_view name) {
    EXPECT_FALSE(fs::exists(absl::StrCat(cache_, "/", name)))
        << name << " was kept";
  }

  std::string work_;
  std::string cache_;
  int64_t unit_ = 0;
};

// Over the limit: 40 units in four entries, limit 25. The two oldest go (40 ->
// 30 -> 20); the a-before-b tie of mtimes is broken by path.
TEST_F(TrimDiskCacheTest, TheOldestEntriesGoFirstTiesByPath) {
  UseCache("over");
  MakeEntry("cas/aa/old", kEntry, kJan1);
  MakeEntry("cas/bb/tie-b", kEntry, kJan1 + kDay);
  MakeEntry("cas/aa/tie-a", kEntry, kJan1 + kDay);
  MakeEntry("ac/cc/new", kEntry, kJan1 + (2 * kDay));
  Trim(kOverLimit);
  ExpectAbsent("cas/aa/old");
  ExpectAbsent("cas/aa/tie-a");
  ExpectPresent("cas/bb/tie-b");
  ExpectPresent("ac/cc/new");
}

TEST_F(TrimDiskCacheTest, AtTheLimitNothingGoes) {
  UseCache("exact");
  MakeEntry("cas/aa/x", kEntry, kJan1);
  MakeEntry("cas/bb/y", kEntry, kJan1 + kDay);
  Trim(2 * kEntry);
  ExpectPresent("cas/aa/x");
  ExpectPresent("cas/bb/y");
}

// A hit refreshes the mtime (Bazel's DiskCacheClient.refresh), so an old file
// that was read last survives.
TEST_F(TrimDiskCacheTest, AHitRefreshesTheMtimeSoTheFileSurvives) {
  UseCache("refreshed");
  MakeEntry("cas/aa/hit", kEntry, kJan1);
  MakeEntry("cas/bb/miss", kEntry, kJan1 + kDay);
  ASSERT_THAT(
      ScriptSetModificationTime(absl::StrCat(cache_, "/cas/aa/hit"), -1),
      IsOk());
  Trim(kEntry);
  ExpectPresent("cas/aa/hit");
  ExpectAbsent("cas/bb/miss");
}

// The directories Bazel keeps beside the entries (its GC lock, scratch) are
// not entries and are not counted.
TEST_F(TrimDiskCacheTest, OtherDirectoriesAreNotCounted) {
  UseCache("others");
  MakeEntry("cas/aa/x", kEntry, kJan1);
  MakeEntry("gc/lock", kLargeEntry, kJan1);
  Trim(kEntry);
  ExpectPresent("cas/aa/x");
  ExpectPresent("gc/lock");
}

// The bound is the blocks the files occupy, not their apparent sizes: five
// 1-byte files add up to 5 bytes, far under a limit of two units, but occupy
// five units, so the three oldest go.
TEST_F(TrimDiskCacheTest, TheBoundIsTheBlocksTheFilesOccupy) {
  UseCache("small");
  for (int n = 1; n <= kSmallFiles; ++n) {
    std::string name = absl::StrCat("cas/aa/small-", n);
    ASSERT_THAT(ScriptWriteFile(absl::StrCat(cache_, "/", name), "x"), IsOk());
    ASSERT_THAT(ScriptSetModificationTime(absl::StrCat(cache_, "/", name),
                                          kJan1 + (n * kDay) + kNoon),
                IsOk());
  }
  Trim(2);
  ExpectAbsent("cas/aa/small-1");
  ExpectAbsent("cas/aa/small-2");
  ExpectAbsent("cas/aa/small-3");
  ExpectPresent("cas/aa/small-4");
  ExpectPresent("cas/aa/small-5");
}

// A stage of the trim that fails fails the trim, and nothing is deleted: a
// sort without room for its temporary files must not look like a trim that
// found nothing to do (a failed trim blocks the save). A program of its own
// that fails (FAILING_PROGRAM) stands in for sort.
TEST_F(TrimDiskCacheTest, AFailingSortFailsTheTrimAndDeletesNothing) {
  UseCache("failing_sort");
  MakeEntry("cas/aa/old", kEntry, kJan1);
  MakeEntry("cas/bb/new", kEntry, kJan1 + kDay);
  std::string fake_bin = absl::StrCat(work_, "/fake-bin");
  fs::create_directories(fake_bin);
  fs::copy_file(ScriptPathFromEnv("FAILING_PROGRAM"),
                absl::StrCat(fake_bin, "/sort"));
  std::vector<std::pair<std::string, std::string>> environment = {
      {"PATH", absl::StrCat(fake_bin, ":", ScriptEnv("PATH"))}};
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                       RunScript(ScriptPathFromEnv("TRIM_SH"),
                                 {cache_, absl::StrCat(kEntry * unit_)},
                                 {.environment = environment}));
  EXPECT_NE(run.exit_code, 0) << "a failed sort left the trim a success";
  ExpectPresent("cas/aa/old");
  ExpectPresent("cas/bb/new");
}

// Two entries of one second whose paths and nanoseconds disagree: the order
// is the mtime's, to the nanosecond, and the path breaks only a tie.
TEST_F(TrimDiskCacheTest, TheNanosecondsOrderEntriesOfOneSecond) {
  UseCache("nanoseconds");
  MakeEntry("cas/aa/newer", kEntry, kJan1);
  MakeEntry("cas/bb/older", kEntry, kJan1);
  ASSERT_THAT(ScriptSetModificationTime(absl::StrCat(cache_, "/cas/aa/newer"),
                                        kJan1, kLaterNs),
              IsOk());
  ASSERT_THAT(ScriptSetModificationTime(absl::StrCat(cache_, "/cas/bb/older"),
                                        kJan1, kEarlierNs),
              IsOk());
  Trim(kEntry);
  ExpectAbsent("cas/bb/older");
  ExpectPresent("cas/aa/newer");
}

// An empty cache and a missing one are fine (the first run of a key).
TEST_F(TrimDiskCacheTest, AnEmptyCacheAndAMissingOneAreFine) {
  UseCache("empty");
  Trim(kEntry);
  cache_ = absl::StrCat(work_, "/missing");
  Trim(kEntry);
}

// Arguments are required and the limit is a number. An empty DIR is a usage
// error (exit 2), not "no cache here": it would otherwise look under /ac and
// /cas.
TEST_F(TrimDiskCacheTest, MisuseIsRefused) {
  std::string script = ScriptPathFromEnv("TRIM_SH");
  UseCache("empty");
  ASSERT_OK_AND_ASSIGN(ScriptOutcome none, RunScript(script, {}));
  EXPECT_NE(none.exit_code, 0) << "no arguments passed";
  ASSERT_OK_AND_ASSIGN(ScriptOutcome lots, RunScript(script, {cache_, "lots"}));
  EXPECT_NE(lots.exit_code, 0) << "a non-numeric limit passed";
  ASSERT_OK_AND_ASSIGN(ScriptOutcome blank, RunScript(script, {"", "10"}));
  EXPECT_EQ(blank.exit_code, 2) << "an empty DIR exited " << blank.exit_code;
}

}  // namespace
}  // namespace dcfs
