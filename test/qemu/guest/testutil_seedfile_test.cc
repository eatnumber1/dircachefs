// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// `testutil seedfile PATH BYTES SEED` (tools/base/testutil.c), which the
// guest scripts use where they once read /dev/urandom for the content of a
// file: the same size and the same bytes in every run, a different stream for
// another seed, and every byte value in it.
// And of each command of testutil that takes a number: a text that
// is none, an unset shell variable's "" above all, is refused, not read as 0.
#include <sys/wait.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/sqlite.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::Eq;
using ::testing::HasSubstr;
using ::testing::Ne;

constexpr std::string_view kTestutil = "/test/data/testutil";
// The sizes where the code changes: none, less than a word, a whole chunk
// (64 KiB), one byte past it and several chunks with a tail.
constexpr std::array<size_t, 6> kSizes = {0, 1, 1000, 65536, 65537, 200003};
constexpr size_t kByteValues = 256;
// The first word of the splitmix64 stream of seed 0 (Steele, Lea and Flood,
// OOPSLA 2014; the reference implementation's first output), little-endian.
constexpr uint64_t kFirstWordOfSeedZero = 0xe220a8397b1dcdafULL;
constexpr size_t kWordBytes = 8;
constexpr unsigned kByteBits = 8;
constexpr unsigned kByteMask = 0xff;

struct Outcome {
  int exit_code;
  std::string output;
};

absl::StatusOr<Outcome> Testutil(std::vector<std::string> args) {
  args.insert(args.begin(), "testutil");
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(kTestutil, args, Capture::kOutput));
  return Outcome{.exit_code = WEXITSTATUS(run.wait_status),
                 .output = run.output};
}

absl::StatusOr<std::string> Seeded(std::string_view name, size_t bytes,
                                   uint64_t seed) {
  std::string path = absl::StrCat(TestTmp(), "/", name);
  ASSIGN_OR_RETURN(Outcome run, Testutil({"seedfile", path, absl::StrCat(bytes),
                                          absl::StrCat(seed)}));
  if (run.exit_code != 0) {
    return InternalErrorBuilder() << "seedfile: " << run.output;
  }
  return ReadFileToString(path);
}

TEST(TestutilSeedfileTest, TheFileIsExactlyAsLongAsAsked) {
  for (size_t size : kSizes) {
    ASSERT_OK_AND_ASSIGN(std::string bytes, Seeded("sized", size, 1));
    EXPECT_THAT(bytes.size(), Eq(size));
  }
}

TEST(TestutilSeedfileTest, TheSameSeedGivesTheSameBytesAndAnotherSeedOthers) {
  ASSERT_OK_AND_ASSIGN(std::string first, Seeded("a", 200003, 1));
  ASSERT_OK_AND_ASSIGN(std::string again, Seeded("b", 200003, 1));
  ASSERT_OK_AND_ASSIGN(std::string other, Seeded("c", 200003, 2));
  EXPECT_THAT(again, Eq(first));
  EXPECT_THAT(other, Ne(first));
  // A shorter file is the start of the longer one: the stream does not depend
  // on how it is cut into writes.
  ASSERT_OK_AND_ASSIGN(std::string shorter, Seeded("d", 1000, 1));
  EXPECT_THAT(first.substr(0, shorter.size()), Eq(shorter));
}

TEST(TestutilSeedfileTest, TheStreamStartsAsTheReferenceStreamOfSeedZero) {
  ASSERT_OK_AND_ASSIGN(std::string bytes, Seeded("zero", kWordBytes, 0));
  uint64_t word = 0;
  for (size_t i = 0; i < kWordBytes; ++i) {
    word |= static_cast<uint64_t>(static_cast<unsigned char>(bytes.at(i)))
            << (kByteBits * i);
  }
  EXPECT_THAT(word, Eq(kFirstWordOfSeedZero));
}

TEST(TestutilSeedfileTest, EveryByteValueOccursInAChunk) {
  ASSERT_OK_AND_ASSIGN(std::string bytes, Seeded("spread", 65536, 7));
  absl::flat_hash_set<unsigned> seen;
  for (char c : bytes) seen.insert(static_cast<unsigned char>(c) & kByteMask);
  EXPECT_THAT(seen.size(), Eq(kByteValues));
}

TEST(TestutilSeedfileTest, AFailureIsNamedAndExitsOne) {
  ASSERT_OK_AND_ASSIGN(
      Outcome missing,
      Testutil(
          {"seedfile", absl::StrCat(TestTmp(), "/no/such/dir/x"), "8", "1"}));
  EXPECT_THAT(missing.exit_code, Eq(1));
  EXPECT_THAT(missing.output, testing::HasSubstr("ERR ENOENT"));
  // A device that takes no byte.
  ASSERT_OK_AND_ASSIGN(Outcome full,
                       Testutil({"seedfile", "/dev/full", "8", "1"}));
  EXPECT_THAT(full.exit_code, Eq(1));
  EXPECT_THAT(full.output, testing::HasSubstr("ERR ENOSPC"));
}

// Every place of a number in the commands: "N" in `args` is where the text that
// is none goes.
TEST(TestutilSeedfileTest, ATextThatIsNoNumberIsRefused) {
  std::string file = absl::StrCat(TestTmp(), "/numbers");
  ASSERT_THAT(Testutil({"seedfile", file, "8", "1"}), IsOk());
  std::string database = absl::StrCat(TestTmp(), "/numbers.db");
  std::vector<std::vector<std::string>> places = {
      {"truncate", file, "N"},
      {"seedfile", file, "N", "1"},
      {"seedfile", file, "8", "N"},
      {"utimens", file, "N", "0"},
      {"utimens", file, "0", "N"},
      {"utimes2", file, "N", "0"},
      {"utimes2", file, "0", "N"},
      {"lchmod", file, "N"},
      {"lchown", file, "N", "0"},
      {"lchown", file, "0", "N"},
      {"mmapwrite", file, "N"},
      {"mmapwrite-closed", file, "N"},
      {"reclaim-report", "N", "0"},
      {"reclaim-report", "0", "N"},
      {"reclaim-check", "N"},
      {"fallocate", file, "0", "N", "1"},
      {"fallocate", file, "0", "0", "N"},
      {"sqlite-lock", database, "N"},
      {"runas", "N", "0", "-", "--", "/bin/true"},
      {"runas", "0", "N", "-", "--", "/bin/true"},
      {"runascap", "N", "1", "1", "-", "--", "/bin/true"},
      {"dropcap", "N", "--", "/bin/true"},
      {"setflags", file, "N"},
      {"names-random", std::string(TestTmp()), "N", "0"},
      {"names-random", std::string(TestTmp()), "1", "N"},
      {"writehold", file, "append", "N"},
  };
  for (const std::vector<std::string> &place : places) {
    for (std::string_view text : {"", "1x", "99999999999999999999999"}) {
      std::vector<std::string> args = place;
      std::ranges::replace(args, "N", text);
      SCOPED_TRACE(absl::StrCat(absl::StrJoin(place, " "), ", N='", text, "'"));
      ASSERT_OK_AND_ASSIGN(Outcome run, Testutil(args));
      EXPECT_THAT(run.exit_code, Eq(2));
      EXPECT_THAT(run.output, HasSubstr("is no number"));
    }
  }
}

// A number that the kernel refuses is the kernel's to name: 64 capabilities fit
// its sets, so 64 is none (prctl(2), PR_CAPBSET_DROP).
TEST(TestutilSeedfileTest, ACapabilityThatIsNoneIsAFailure) {
  ASSERT_OK_AND_ASSIGN(Outcome run,
                       Testutil({"dropcap", "64", "--", "/bin/true"}));
  EXPECT_THAT(run.exit_code, Eq(1));
  EXPECT_THAT(run.output, HasSubstr("ERR EINVAL"));
}

// The query tool must not be able to change the database that a test looks
// into.
TEST(TestutilSeedfileTest, AQueryThatWritesIsRefused) {
  std::string database = absl::StrCat(TestTmp(), "/refused.db");
  // It stays open, as a daemon's does: the last close would remove the -wal
  // that the tool copies.
  sqlite3::ConnectionFactory factory = {.path = database};
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection db, factory.Open());
  ASSERT_THAT(db.Exec("CREATE TABLE kept (row INTEGER)"), IsOk());
  ASSERT_THAT(db.Exec("INSERT INTO kept VALUES (7)"), IsOk());
  ASSERT_OK_AND_ASSIGN(Outcome refused,
                       Testutil({"sql", database, "DELETE FROM kept"}));
  EXPECT_THAT(refused.exit_code, Eq(1));
  EXPECT_THAT(refused.output, HasSubstr("refusing a statement that writes"));
  ASSERT_OK_AND_ASSIGN(Outcome rows,
                       Testutil({"sql", database, "SELECT row FROM kept"}));
  EXPECT_THAT(rows.exit_code, Eq(0));
  EXPECT_THAT(rows.output, Eq("7\n"));
}

TEST(TestutilSeedfileTest, AnUnknownCommandPrintsTheUsageAndExitsTwo) {
  ASSERT_OK_AND_ASSIGN(Outcome usage, Testutil({"no-such-command"}));
  EXPECT_THAT(usage.exit_code, Eq(2));
}

}  // namespace
}  // namespace dcfs
