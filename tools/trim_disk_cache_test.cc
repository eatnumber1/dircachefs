// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of tools/trim_disk_cache.h over a fake disk cache: ac/ entries
// that are ActionResult messages naming cas/ blobs of known sizes and mtimes.
// The lightest actions are kept while they fit, whatever their age; among
// equal weights the newest; a blob shared by kept actions counts once; the
// blobs of dropped actions and blobs nobody names go. CI's disk cache kept
// what the last run wrote last (the tests and the guest images) and lost its
// compiles and lint (run 50621104275), which a trim by mtime alone does.
#include "tools/trim_disk_cache.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

// Seconds from the epoch of 2026-01-01 00:00:00 UTC.
constexpr int64_t kJan1 = 1767225600;
constexpr int64_t kDay = 86400;
constexpr size_t kHashLength = 64;
constexpr size_t kPrefixLength = 2;
constexpr int64_t kBlockBytes = 512;
// Protocol buffer tags of length-delimited fields and the digest's size field.
constexpr char kSizeTag = 0x10;
constexpr char kOutputFilesTag = 0x12;
constexpr char kOutputDirectoriesTag = 0x1a;
constexpr char kStdoutTag = 0x32;
constexpr char kStderrTag = 0x42;
constexpr char kDigestFieldTag = 0x12;
constexpr char kTreeDigestTag = 0x1a;
constexpr char kHashTag = 0x0a;
constexpr char kPathTag = 0x0a;
constexpr char kTreeRootTag = 0x0a;
constexpr char kTreeChildrenTag = 0x12;
constexpr char kFixed64Tag = 0x79;
constexpr char kFixed32Tag = 0x7d;
constexpr size_t kFixed64Bytes = 8;
constexpr size_t kFixed32Bytes = 4;
constexpr char kDirectoryFilesTag = 0x0a;
constexpr char kRootIgnoresModes[] = "root ignores file modes";
constexpr mode_t kNoAccess = 0;
constexpr mode_t kReadOnlyDirectory = 0555;
constexpr mode_t kUsualDirectory = 0755;
constexpr mode_t kUsualFile = 0644;
// The file type of a FIFO (S_IFIFO) in a mode.
constexpr mode_t kFifoType = 010000;
constexpr mode_t kFifoMode = kFifoType | kUsualFile;
constexpr int64_t kSmall = 2;
constexpr int64_t kLarge = 20;
constexpr int64_t kEntryUnits = 1;
// The newest action (21 units with its entry) fits with one small action (24)
// and not with both (27): a trim by age keeps it and the newer small one and
// drops the oldest.
constexpr int64_t kRoomForTheLargeOne = 25;
// Room for one small blob and not for an action that names one.
constexpr int64_t kTooLittle = 3;

// A length-delimited field with the one-byte tag.
std::string Delimited(char tag, std::string_view payload) {
  return absl::StrCat(std::string(1, tag),
                      std::string(1, static_cast<char>(payload.size())),
                      payload);
}

// A Digest message of the hash `name` (a letter, repeated) and a size.
std::string DigestOf(char name) {
  return absl::StrCat(Delimited(kHashTag, std::string(kHashLength, name)),
                      std::string(1, kSizeTag), std::string(1, '\x01'));
}

std::string HashOf(char name) {
  std::string hash(kHashLength, name);
  return hash;
}

class TrimDiskCacheTest : public ::testing::Test {
 protected:
  // `unit_` is what a 1-byte file occupies on this file system (a block: 512
  // bytes or more); sizes and limits count units, so that they mean the same
  // on any file system.
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(cache_, ScriptNewDirectory("cache"));
    std::string probe = absl::StrCat(cache_, "/probe");
    ASSERT_THAT(ScriptWriteFile(probe, "x"), IsOk());
    ASSERT_OK_AND_ASSIGN(unit_, ScriptDiskBytes(probe));
    ASSERT_GE(unit_, kBlockBytes);
    ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, probe, 0), IsOk());
  }

  std::string Path(std::string_view sub, std::string_view hash) {
    return absl::StrCat(cache_, "/", sub, "/", hash.substr(0, kPrefixLength),
                        "/", hash);
  }

  static void Write(const std::string &path, std::string_view content,
                    int64_t mtime) {
    ASSERT_THAT(ScriptWriteFile(path, content), IsOk());
    ASSERT_THAT(ScriptSetModificationTime(path, mtime), IsOk());
  }

  // A blob named `name` (a letter) of `units` units.
  void Blob(char name, int64_t units) {
    Write(Path("cas", HashOf(name)),
          std::string(static_cast<size_t>(units * unit_), 'x'), kJan1);
  }

  // An action named `name` whose result is the message `result`.
  void Action(char name, std::string_view result, int64_t age_days) {
    Write(Path("ac", HashOf(name)), result, kJan1 + (age_days * kDay));
  }

  // An action `name` naming one output file blob `blob`.
  void FileAction(char name, char blob, int64_t age_days) {
    Action(
        name,
        Delimited(kOutputFilesTag, Delimited(kDigestFieldTag, DigestOf(blob))),
        age_days);
  }

  // An action `name` naming the blob `blob` as its output file `path`.
  void PathAction(char name, std::string_view path, char blob,
                  int64_t age_days) {
    Action(name,
           Delimited(kOutputFilesTag,
                     absl::StrCat(Delimited(kPathTag, path),
                                  Delimited(kDigestFieldTag, DigestOf(blob)))),
           age_days);
  }

  absl::StatusOr<TrimDiskCacheReport> Trim(int64_t limit_units) {
    return TrimDiskCache(cache_, limit_units * unit_);
  }

  bool Has(std::string_view sub, char name) {
    return BackingFstatat(DirFd::kCwd, Path(sub, HashOf(name)), 0).ok();
  }

  // Root reads and deletes whatever the modes say: the tests that rest on a
  // mode do not run as root.
  static bool RunsAsRoot() { return syscalls::geteuid() == 0; }

  static void SetMode(const std::string &path, mode_t mode) {
    ASSERT_THAT(BackingFchmodat(DirFd::kCwd, path, mode, 0), IsOk());
  }

  std::string cache_;
  int64_t unit_ = 0;
};

// The newest action has the large blob: a trim by age keeps it and loses the
// oldest small action; this one keeps both small ones, as the next run's
// compiles and lint are the small outputs.
TEST_F(TrimDiskCacheTest, SmallActionsSurviveALargeNewerOne) {
  Blob('a', kSmall);
  FileAction('A', 'a', 0);
  Blob('b', kSmall);
  FileAction('B', 'b', 1);
  Blob('c', kLarge);
  FileAction('C', 'c', 2);
  ASSERT_OK_AND_ASSIGN(TrimDiskCacheReport report, Trim(kRoomForTheLargeOne));
  EXPECT_TRUE(Has("ac", 'A') && Has("cas", 'a'));
  EXPECT_TRUE(Has("ac", 'B') && Has("cas", 'b'));
  EXPECT_FALSE(Has("ac", 'C'));
  EXPECT_FALSE(Has("cas", 'c'));
  EXPECT_EQ(report.kept_actions, 2);
  EXPECT_EQ(report.removed_actions, 1);
  EXPECT_EQ(report.removed_files, 2);
  EXPECT_EQ(report.kept_bytes, 2 * (kSmall + kEntryUnits) * unit_);
}

// Equal weights: the least recently stored or read goes first, ties by path.
TEST_F(TrimDiskCacheTest, EqualActionsLoseTheOldestFirstTiesByPath) {
  Blob('a', kSmall);
  Blob('b', kSmall);
  Blob('c', kSmall);
  Blob('d', kSmall);
  FileAction('A', 'a', 0);
  FileAction('B', 'b', 1);
  FileAction('C', 'c', 1);
  FileAction('D', 'd', 2);
  ASSERT_THAT(Trim(2 * (kSmall + kEntryUnits)), IsOk());
  EXPECT_FALSE(Has("ac", 'A'));
  EXPECT_FALSE(Has("ac", 'C'));
  EXPECT_TRUE(Has("ac", 'B'));
  EXPECT_TRUE(Has("ac", 'D'));
}

// Two kept actions naming one blob pay for it once.
TEST_F(TrimDiskCacheTest, ASharedBlobCountsOnce) {
  Blob('a', kSmall);
  FileAction('A', 'a', 0);
  FileAction('B', 'a', 1);
  ASSERT_OK_AND_ASSIGN(TrimDiskCacheReport report,
                       Trim(kSmall + (2 * kEntryUnits)));
  EXPECT_EQ(report.kept_actions, 2);
  EXPECT_TRUE(Has("cas", 'a'));
}

// A blob no entry names, and the blobs of a dropped action, are deleted even
// when the cache is under the limit's room for them.
TEST_F(TrimDiskCacheTest, BlobsNobodyKeepsAreDeleted) {
  Blob('a', kSmall);
  FileAction('A', 'a', 0);
  Blob('z', kSmall);
  ASSERT_THAT(Trim(kLarge), IsOk());
  EXPECT_TRUE(Has("cas", 'a'));
  EXPECT_FALSE(Has("cas", 'z'));
}

TEST_F(TrimDiskCacheTest, UnderTheLimitNothingOfAnActionGoes) {
  Blob('a', kSmall);
  FileAction('A', 'a', 0);
  ASSERT_OK_AND_ASSIGN(TrimDiskCacheReport report, Trim(kLarge));
  EXPECT_EQ(report.removed_files, 0);
  EXPECT_TRUE(Has("ac", 'A') && Has("cas", 'a'));
}

// stdout and stderr are blobs of the action.
TEST_F(TrimDiskCacheTest, StdoutAndStderrBlobsBelongToTheAction) {
  Blob('o', kSmall);
  Blob('e', kSmall);
  Action('A',
         absl::StrCat(Delimited(kStdoutTag, DigestOf('o')),
                      Delimited(kStderrTag, DigestOf('e'))),
         0);
  ASSERT_THAT(Trim(kLarge), IsOk());
  EXPECT_TRUE(Has("cas", 'o') && Has("cas", 'e'));
  ASSERT_THAT(Trim(kTooLittle), IsOk());
  EXPECT_FALSE(Has("cas", 'o') || Has("cas", 'e') || Has("ac", 'A'));
}

// An output directory is a tree blob naming file blobs: all belong to it.
TEST_F(TrimDiskCacheTest, AnOutputDirectoryKeepsItsTreeAndFiles) {
  std::string file_node =
      Delimited(kDirectoryFilesTag, Delimited(kDigestFieldTag, DigestOf('f')));
  Write(Path("cas", HashOf('t')), Delimited(kTreeRootTag, file_node), kJan1);
  Blob('f', kSmall);
  Action('A',
         Delimited(kOutputDirectoriesTag,
                   Delimited(kTreeDigestTag, DigestOf('t'))),
         0);
  ASSERT_THAT(Trim(kLarge), IsOk());
  EXPECT_TRUE(Has("cas", 't') && Has("cas", 'f'));
  ASSERT_THAT(Trim(kTooLittle), IsOk());
  EXPECT_FALSE(Has("cas", 't') || Has("cas", 'f') || Has("ac", 'A'));
}

// An entry whose result is not read in full names outputs unknown: it goes,
// and its real blobs with it, so that no later hit finds outputs missing.
TEST_F(TrimDiskCacheTest, AnEntryNotReadInFullGoesWithItsBlobs) {
  Action('A', std::string(static_cast<size_t>(unit_), '\xff'), 0);
  // A good OutputFile, then a field whose length runs past the end.
  Blob('a', kSmall);
  Action(
      'B',
      absl::StrCat(
          Delimited(kOutputFilesTag, Delimited(kDigestFieldTag, DigestOf('a'))),
          std::string(1, kOutputFilesTag), std::string(1, '\x7f'), "xy"),
      1);
  // A malformed Digest inside a good OutputFile.
  Action('C',
         Delimited(kOutputFilesTag,
                   Delimited(kDigestFieldTag, std::string(1, '\xff'))),
         2);
  ASSERT_OK_AND_ASSIGN(TrimDiskCacheReport report, Trim(kLarge));
  EXPECT_EQ(report.kept_actions, 0);
  EXPECT_FALSE(Has("ac", 'A') || Has("ac", 'B') || Has("ac", 'C'));
  EXPECT_FALSE(Has("cas", 'a'));
}

// An action whose output blob is gone would hit with the output missing: it
// goes. The empty digest has no blob and is not missing.
TEST_F(TrimDiskCacheTest, AnActionNamingAnAbsentBlobGoes) {
  FileAction('A', 'a', 0);
  Blob('b', kSmall);
  FileAction('B', 'b', 1);
  ASSERT_THAT(Trim(kLarge), IsOk());
  EXPECT_FALSE(Has("ac", 'A'));
  EXPECT_TRUE(Has("ac", 'B') && Has("cas", 'b'));
}

TEST_F(TrimDiskCacheTest, TheEmptyDigestNeedsNoBlob) {
  std::string empty(
      "\x0a\x40"
      "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  Action('A', Delimited(kOutputFilesTag, Delimited(kDigestFieldTag, empty)), 0);
  ASSERT_THAT(Trim(kLarge), IsOk());
  EXPECT_TRUE(Has("ac", 'A'));
}

// A fixed64 field with too few bytes is malformed even where, were the bytes
// taken anyway, the next bytes of the buffer would parse as a field whose
// length is exactly what remains: that must still drop the action.
TEST_F(TrimDiskCacheTest, ATruncatedFixedFieldIsNotSkippedIntoWhatFollows) {
  // 2^64 - 16 as a varint.
  std::string huge = "\xf0\xff\xff\xff\xff\xff\xff\xff\xff\x01";
  std::string filler =
      absl::StrCat("xyz", std::string(1, kOutputFilesTag), huge);
  constexpr char kUnknownFieldTag = 0x4a;
  std::string digest = absl::StrCat(std::string(1, kFixed64Tag), "abc");
  std::string output_file = absl::StrCat(Delimited(kDigestFieldTag, digest),
                                         Delimited(kUnknownFieldTag, filler));
  Action('A', Delimited(kOutputFilesTag, output_file), 0);
  ASSERT_THAT(Trim(kLarge), IsOk());
  EXPECT_FALSE(Has("ac", 'A'));
}

// A named tree that is gone, or is no tree, leaves the action's files unknown.
TEST_F(TrimDiskCacheTest, AMissingOrUnreadableTreeDropsTheAction) {
  Blob('f', kSmall);
  Action('A',
         Delimited(kOutputDirectoriesTag,
                   Delimited(kTreeDigestTag, DigestOf('t'))),
         0);
  Write(Path("cas", HashOf('u')), std::string(1, '\xff'), kJan1);
  Action('B',
         Delimited(kOutputDirectoriesTag,
                   Delimited(kTreeDigestTag, DigestOf('u'))),
         1);
  ASSERT_THAT(Trim(kLarge), IsOk());
  EXPECT_FALSE(Has("ac", 'A') || Has("ac", 'B'));
  EXPECT_FALSE(Has("cas", 'u'));
}

// The Directories of a tree other than its root (Tree.children) hold files
// of the output directory too.
TEST_F(TrimDiskCacheTest, AnOutputDirectoryKeepsTheFilesOfItsChildren) {
  std::string root = Delimited(
      kTreeRootTag,
      Delimited(kDirectoryFilesTag, Delimited(kDigestFieldTag, DigestOf('f'))));
  std::string child = Delimited(
      kTreeChildrenTag,
      Delimited(kDirectoryFilesTag, Delimited(kDigestFieldTag, DigestOf('g'))));
  Write(Path("cas", HashOf('t')), absl::StrCat(root, child), kJan1);
  Blob('f', kSmall);
  Blob('g', kSmall);
  Action('A',
         Delimited(kOutputDirectoriesTag,
                   Delimited(kTreeDigestTag, DigestOf('t'))),
         0);
  ASSERT_THAT(Trim(kLarge), IsOk());
  EXPECT_TRUE(Has("cas", 'f') && Has("cas", 'g') && Has("ac", 'A'));
}

// Fixed-width fields of other messages are skipped, not mistaken for a
// malformed result.
TEST_F(TrimDiskCacheTest, FixedWidthFieldsAreSkipped) {
  Blob('a', kSmall);
  Action('A',
         absl::StrCat(
             std::string(1, kFixed64Tag), std::string(kFixed64Bytes, '\0'),
             std::string(1, kFixed32Tag), std::string(kFixed32Bytes, '\0'),
             Delimited(kOutputFilesTag,
                       Delimited(kDigestFieldTag, DigestOf('a')))),
         0);
  ASSERT_THAT(Trim(kLarge), IsOk());
  EXPECT_TRUE(Has("ac", 'A') && Has("cas", 'a'));
}

// A fixed-width field cut short is a malformed result.
TEST_F(TrimDiskCacheTest, ATruncatedFixedWidthFieldDropsTheAction) {
  Action('A', absl::StrCat(std::string(1, kFixed64Tag), "abc"), 0);
  Action('B', absl::StrCat(std::string(1, kFixed32Tag), "ab"), 1);
  ASSERT_THAT(Trim(kLarge), IsOk());
  EXPECT_FALSE(Has("ac", 'A') || Has("ac", 'B'));
}

// Equal weights in one second: the nanoseconds order them, not the path
// (A sorts first, and is the older).
TEST_F(TrimDiskCacheTest, TheNanosecondsOrderActionsOfOneSecond) {
  Blob('a', kSmall);
  Blob('b', kSmall);
  FileAction('A', 'a', 0);
  FileAction('B', 'b', 0);
  ASSERT_THAT(ScriptSetModificationTime(Path("ac", HashOf('A')), kJan1, 1),
              IsOk());
  ASSERT_THAT(ScriptSetModificationTime(Path("ac", HashOf('B')), kJan1, 2),
              IsOk());
  ASSERT_THAT(Trim(kSmall + kEntryUnits), IsOk());
  EXPECT_FALSE(Has("ac", 'A'));
  EXPECT_TRUE(Has("ac", 'B'));
}

class TrimUnreadableCacheTest : public TrimDiskCacheTest,
                                public testing::WithParamInterface<
                                    bedrock::NamedInput<std::string_view>> {};

// A cache that cannot be read is an error, not a trim that found nothing: the
// caller must not save it. ac is a file here, not a directory.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(TrimUnreadableCacheTest, IsAnError) {
  Write(absl::StrCat(cache_, GetParam().input), "x", kJan1);
  EXPECT_FALSE(Trim(kLarge).ok());
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(Cases, TrimUnreadableCacheTest,
                         testing::Values(
                             bedrock::NamedInput<std::string_view>{
                                 "AnUnreadableCacheIsAnError", "/ac"},
                             bedrock::NamedInput<std::string_view>{
                                 "ABlobDirectoryThatIsNoDirectoryIsAnError",
                                 "/cas"}),
                         bedrock::CaseName());

// Only ac/ and cas/ are the cache's entries.
TEST_F(TrimDiskCacheTest, OtherDirectoriesAreLeftAlone) {
  Blob('a', kSmall);
  FileAction('A', 'a', 0);
  Write(absl::StrCat(cache_, "/gc/lock"),
        std::string(static_cast<size_t>(kLarge * unit_), 'x'), kJan1);
  ASSERT_THAT(Trim(kTooLittle), IsOk());
  EXPECT_TRUE(
      BackingFstatat(DirFd::kCwd, absl::StrCat(cache_, "/gc/lock"), 0).ok());
}

// A missing cache and an empty one are fine (the first run of a key).
TEST_F(TrimDiskCacheTest, AnEmptyCacheAndAMissingOneAreFine) {
  ASSERT_THAT(Trim(1), IsOk());
  EXPECT_THAT(TrimDiskCache(absl::StrCat(cache_, "/missing"), 1), IsOk());
}

// Fields a result has that name no blob are passed over: a path, a field of
// the wrong wire type where a message is expected, an exit code, raw stdout.
TEST_F(TrimDiskCacheTest, FieldsThatNameNoBlobArePassedOver) {
  Blob('a', kSmall);
  Blob('o', kSmall);
  std::string output_file = absl::StrCat(
      Delimited(kHashTag, "path"), std::string("\x10\x05"),
      Delimited(kDigestFieldTag,
                absl::StrCat(std::string("\x08\x01"), DigestOf('a'))));
  Action(
      'A',
      absl::StrCat(std::string("\x20\x00", 2), Delimited('\x2a', "raw"),
                   Delimited(kOutputFilesTag, output_file),
                   Delimited(kStdoutTag, absl::StrCat(std::string("\x08\x01"),
                                                      DigestOf('o')))),
      0);
  ASSERT_THAT(Trim(kLarge), IsOk());
  EXPECT_TRUE(Has("ac", 'A') && Has("cas", 'a') && Has("cas", 'o'));
}

// A tree's fields that are no root or child, and a directory's that are no
// file, name no blobs.
TEST_F(TrimDiskCacheTest, TreeFieldsThatAreNoFilesArePassedOver) {
  std::string directory = absl::StrCat(
      std::string("\x08\x01"), Delimited('\x12', "subdirectory"),
      Delimited(kDirectoryFilesTag, Delimited(kDigestFieldTag, DigestOf('f'))));
  Write(Path("cas", HashOf('t')),
        absl::StrCat(std::string("\x18\x01"), Delimited('\x1a', "other"),
                     Delimited(kTreeRootTag, directory)),
        kJan1);
  Blob('f', kSmall);
  Action('A',
         Delimited(kOutputDirectoriesTag,
                   Delimited(kTreeDigestTag, DigestOf('t'))),
         0);
  ASSERT_THAT(Trim(kLarge), IsOk());
  EXPECT_TRUE(Has("ac", 'A') && Has("cas", 't') && Has("cas", 'f'));
}

// A length that never ends, and a wire type no field of the messages has,
// make a result unreadable.
TEST_F(TrimDiskCacheTest, AMalformedLengthOrWireTypeDropsTheAction) {
  Action('A', "\x12\xff", 0);
  Action('B', "\x0b", 1);
  ASSERT_THAT(Trim(kLarge), IsOk());
  EXPECT_FALSE(Has("ac", 'A') || Has("ac", 'B'));
}

// Entries that are no regular file and no directory (a symlink, a FIFO) are
// not the cache's and are left alone.
TEST_F(TrimDiskCacheTest, SymlinksAndFifosAreLeftAlone) {
  Blob('a', kSmall);
  std::string link = absl::StrCat(cache_, "/cas/aa/link");
  std::string fifo = absl::StrCat(cache_, "/cas/aa/fifo");
  ASSERT_THAT(BackingSymlinkat("nowhere", DirFd::kCwd, link), IsOk());
  ASSERT_THAT(BackingMknodat(DirFd::kCwd, fifo, kFifoMode, 0), IsOk());
  ASSERT_THAT(Trim(kLarge), IsOk());
  EXPECT_FALSE(Has("cas", 'a'));
  EXPECT_TRUE(BackingFstatat(DirFd::kCwd, link, AT_SYMLINK_NOFOLLOW).ok());
  EXPECT_TRUE(BackingFstatat(DirFd::kCwd, fifo, AT_SYMLINK_NOFOLLOW).ok());
}

// What it cannot read it fails on, and the caller does not save.
TEST_F(TrimDiskCacheTest, AnEntryItCannotReadIsAnError) {
  if (RunsAsRoot()) GTEST_SKIP() << kRootIgnoresModes;
  Blob('a', kSmall);
  FileAction('A', 'a', 0);
  SetMode(Path("ac", HashOf('A')), kNoAccess);
  EXPECT_FALSE(Trim(kLarge).ok());
  SetMode(Path("ac", HashOf('A')), kUsualFile);
}

TEST_F(TrimDiskCacheTest, ATreeItCannotReadIsAnError) {
  if (RunsAsRoot()) GTEST_SKIP() << kRootIgnoresModes;
  Write(Path("cas", HashOf('t')), "x", kJan1);
  Action('A',
         Delimited(kOutputDirectoriesTag,
                   Delimited(kTreeDigestTag, DigestOf('t'))),
         0);
  SetMode(Path("cas", HashOf('t')), kNoAccess);
  EXPECT_FALSE(Trim(kLarge).ok());
  SetMode(Path("cas", HashOf('t')), kUsualFile);
}

// A file it cannot delete fails the trim: an action's entry, and a blob.
TEST_F(TrimDiskCacheTest, AFileItCannotDeleteIsAnError) {
  if (RunsAsRoot()) GTEST_SKIP() << kRootIgnoresModes;
  Blob('a', kSmall);
  FileAction('A', 'a', 0);
  std::string entries = absl::StrCat(cache_, "/ac/", HashOf('A').substr(0, 2));
  SetMode(entries, kReadOnlyDirectory);
  EXPECT_FALSE(Trim(1).ok());
  SetMode(entries, kUsualDirectory);
  Blob('z', kSmall);
  std::string blobs = absl::StrCat(cache_, "/cas/", HashOf('z').substr(0, 2));
  SetMode(blobs, kReadOnlyDirectory);
  EXPECT_FALSE(Trim(kLarge).ok());
  SetMode(blobs, kUsualDirectory);
}

// The cut-off of the tests of the age mode: two days after the first.
constexpr int64_t kCutDays = 2;

// The age mode keeps what was read or written since the cut-off and nothing
// else: the old entries go with the blobs only they name, and a blob an old
// and a new entry share stays.
TEST_F(TrimDiskCacheTest, TheAgeModeKeepsWhatWasUsedSinceTheCutOff) {
  Blob('a', kSmall);
  FileAction('A', 'a', 0);
  Blob('b', kSmall);
  FileAction('B', 'b', 1);
  FileAction('S', 'b', kCutDays + 1);
  Blob('c', kSmall);
  FileAction('C', 'c', kCutDays + 1);
  Blob('s', kSmall);
  FileAction('N', 's', kCutDays);
  ASSERT_OK_AND_ASSIGN(
      TrimDiskCacheReport report,
      TrimDiskCacheOlderThan(cache_, kJan1 + (kCutDays * kDay)));
  EXPECT_FALSE(Has("ac", 'A'));
  EXPECT_FALSE(Has("cas", 'a'));
  EXPECT_FALSE(Has("ac", 'B'));
  // The blob b is named by a kept entry, whatever its own age.
  EXPECT_TRUE(Has("ac", 'S'));
  EXPECT_TRUE(Has("cas", 'b'));
  EXPECT_TRUE(Has("ac", 'C'));
  EXPECT_TRUE(Has("cas", 'c'));
  // An entry of exactly the cut-off stays.
  EXPECT_TRUE(Has("ac", 'N'));
  EXPECT_TRUE(Has("cas", 's'));
  EXPECT_EQ(report.kept_actions, 3);
  EXPECT_EQ(report.removed_actions, 2);
  EXPECT_EQ(report.removed_files, 3);
  EXPECT_EQ(report.kept_bytes, 3 * (kSmall + kEntryUnits) * unit_);
}

// A blob no entry names goes if it is old and stays if it was read since.
TEST_F(TrimDiskCacheTest, TheAgeModeDropsOldUnnamedBlobsOnly) {
  Blob('o', kSmall);
  Write(Path("cas", HashOf('n')),
        std::string(static_cast<size_t>(kSmall * unit_), 'x'),
        kJan1 + (kCutDays * kDay));
  ASSERT_THAT(TrimDiskCacheOlderThan(cache_, kJan1 + (kCutDays * kDay)),
              IsOk());
  EXPECT_FALSE(Has("cas", 'o'));
  EXPECT_TRUE(Has("cas", 'n'));
}

// A new entry whose blob is gone would hit with its output missing: it goes.
TEST_F(TrimDiskCacheTest, TheAgeModeDropsAnEntryWhoseBlobIsGone) {
  FileAction('A', 'a', kCutDays + 1);
  ASSERT_THAT(TrimDiskCacheOlderThan(cache_, kJan1 + (kCutDays * kDay)),
              IsOk());
  EXPECT_FALSE(Has("ac", 'A'));
}

// The empty blob is never stored: an entry naming it stays.
TEST_F(TrimDiskCacheTest, TheAgeModeKeepsAnEntryNamingTheEmptyDigest) {
  constexpr std::string_view kEmpty =
      "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
  std::string digest =
      absl::StrCat(Delimited(kHashTag, kEmpty), std::string(1, kSizeTag),
                   std::string(1, '\0'));
  Action('E', Delimited(kOutputFilesTag, Delimited(kDigestFieldTag, digest)),
         kCutDays + 1);
  ASSERT_THAT(TrimDiskCacheOlderThan(cache_, kJan1 + (kCutDays * kDay)),
              IsOk());
  EXPECT_TRUE(Has("ac", 'E'));
}

TEST_F(TrimDiskCacheTest, TheAgeModeLeavesAMissingCacheBe) {
  EXPECT_THAT(TrimDiskCacheOlderThan(absl::StrCat(cache_, "/nothing"), kJan1),
              IsOk());
}

TEST_F(TrimDiskCacheTest, TheAgeModeFailsOnAnUnreadableEntry) {
  if (RunsAsRoot()) GTEST_SKIP() << kRootIgnoresModes;
  Blob('a', kSmall);
  FileAction('A', 'a', kCutDays + 1);
  SetMode(Path("ac", HashOf('A')), kNoAccess);
  EXPECT_FALSE(TrimDiskCacheOlderThan(cache_, kJan1).ok());
  SetMode(Path("ac", HashOf('A')), kUsualFile);
}

TEST_F(TrimDiskCacheTest, TheAgeModeFailsOnABlobDirectoryThatIsNoDirectory) {
  Write(absl::StrCat(cache_, "/cas"), "x", kJan1);
  EXPECT_FALSE(TrimDiskCacheOlderThan(cache_, kJan1).ok());
}

// Two used entries naming one blob keep it once.
TEST_F(TrimDiskCacheTest, TheAgeModeCountsASharedBlobOnce) {
  Blob('a', kSmall);
  FileAction('A', 'a', kCutDays);
  FileAction('B', 'a', kCutDays + 1);
  ASSERT_OK_AND_ASSIGN(
      TrimDiskCacheReport report,
      TrimDiskCacheOlderThan(cache_, kJan1 + (kCutDays * kDay)));
  EXPECT_EQ(report.kept_actions, 2);
  EXPECT_EQ(report.kept_bytes, ((2 * kEntryUnits) + kSmall) * unit_);
}

// A file it cannot delete fails the trim: an old entry, and an old blob.
TEST_F(TrimDiskCacheTest, TheAgeModeFailsOnAFileItCannotDelete) {
  if (RunsAsRoot()) GTEST_SKIP() << kRootIgnoresModes;
  FileAction('A', 'a', 0);
  std::string entries = absl::StrCat(cache_, "/ac/", HashOf('A').substr(0, 2));
  SetMode(entries, kReadOnlyDirectory);
  EXPECT_FALSE(TrimDiskCacheOlderThan(cache_, kJan1 + kDay).ok());
  SetMode(entries, kUsualDirectory);
  Blob('z', kSmall);
  std::string blobs = absl::StrCat(cache_, "/cas/", HashOf('z').substr(0, 2));
  SetMode(blobs, kReadOnlyDirectory);
  EXPECT_FALSE(TrimDiskCacheOlderThan(cache_, kJan1 + kDay).ok());
  SetMode(blobs, kUsualDirectory);
}

TEST_F(TrimDiskCacheTest, TheProgramTrimsByAge) {
  std::string program = ScriptPathFromEnv("TRIM_DISK_CACHE");
  ASSERT_OK_AND_ASSIGN(ScriptOutcome no_number,
                       RunScript(program, {"--older-than=soon", cache_}));
  EXPECT_EQ(no_number.exit_code, 2);
  ASSERT_OK_AND_ASSIGN(ScriptOutcome no_directory,
                       RunScript(program, {"--older-than=5"}));
  EXPECT_EQ(no_directory.exit_code, 2);
  ASSERT_OK_AND_ASSIGN(ScriptOutcome negative,
                       RunScript(program, {"--older-than=-1", cache_}));
  EXPECT_EQ(negative.exit_code, 2);
  ASSERT_OK_AND_ASSIGN(ScriptOutcome blank,
                       RunScript(program, {"--older-than=5", ""}));
  EXPECT_EQ(blank.exit_code, 2);
  Blob('a', kSmall);
  FileAction('A', 'a', 0);
  Blob('b', kSmall);
  FileAction('B', 'b', kCutDays + 1);
  ASSERT_OK_AND_ASSIGN(
      ScriptOutcome run,
      RunScript(
          program,
          {absl::StrCat("--older-than=", kJan1 + (kCutDays * kDay)), cache_}));
  EXPECT_EQ(run.exit_code, 0) << run.output;
  EXPECT_THAT(run.output, ::testing::HasSubstr("removed 1 actions, 2 files"));
  EXPECT_FALSE(Has("ac", 'A'));
  EXPECT_TRUE(Has("ac", 'B'));
  ASSERT_OK_AND_ASSIGN(
      ScriptOutcome failed,
      RunScript(program,
                {"--older-than=1", absl::StrCat(cache_, "/unreadable")}));
  EXPECT_EQ(failed.exit_code, 0) << "a cache that is not there is empty";
  Write(absl::StrCat(cache_, "/unreadable2/ac"), "x", kJan1);
  ASSERT_OK_AND_ASSIGN(
      ScriptOutcome broken,
      RunScript(program,
                {"--older-than=1", absl::StrCat(cache_, "/unreadable2")}));
  EXPECT_EQ(broken.exit_code, 1);
}

// What the run used comes first, whatever its weight: light entries of old
// runs, which nothing asks for again, had filled the cache and pushed out the
// objects of this one (run 51184973690: 43,925 kept, 10,629 hit).
TEST_F(TrimDiskCacheTest, WhatTheRunUsedIsKeptBeforeLighterLeftovers) {
  Blob('o', kSmall);
  FileAction('O', 'o', 0);
  Blob('n', 2 * kSmall);
  FileAction('N', 'n', kCutDays + 1);
  int64_t room = (kEntryUnits + (2 * kSmall)) * unit_;
  ASSERT_THAT(TrimDiskCache(cache_, room, kJan1 + (kCutDays * kDay)), IsOk());
  EXPECT_TRUE(Has("ac", 'N'));
  EXPECT_TRUE(Has("cas", 'n'));
  EXPECT_FALSE(Has("ac", 'O'));
  EXPECT_FALSE(Has("cas", 'o'));
}

// A run that ended early used little: what it did not reach stays while there
// is room, lightest first.
TEST_F(TrimDiskCacheTest, LeftoversFillTheRoomTheRunLeaves) {
  Blob('o', kSmall);
  FileAction('O', 'o', 0);
  Blob('p', kLarge);
  FileAction('P', 'p', 0);
  Blob('n', 2 * kSmall);
  FileAction('N', 'n', kCutDays);
  int64_t room = ((2 * kEntryUnits) + (2 * kSmall) + kSmall) * unit_;
  ASSERT_THAT(TrimDiskCache(cache_, room, kJan1 + (kCutDays * kDay)), IsOk());
  EXPECT_TRUE(Has("ac", 'N')) << "used at the very start of the run";
  EXPECT_TRUE(Has("ac", 'O'));
  EXPECT_FALSE(Has("ac", 'P'));
}

TEST_F(TrimDiskCacheTest, TheProgramTakesWhenTheRunBegan) {
  std::string program = ScriptPathFromEnv("TRIM_DISK_CACHE");
  Blob('o', kSmall);
  FileAction('O', 'o', 0);
  Blob('n', 2 * kSmall);
  FileAction('N', 'n', kCutDays + 1);
  std::string room = absl::StrCat((kEntryUnits + (2 * kSmall)) * unit_);
  std::string since = absl::StrCat("--used-since=", kJan1 + (kCutDays * kDay));
  for (std::vector<std::string> misuse :
       {std::vector<std::string>{"--used-since=", cache_, room},
        {"--used-since=-1", cache_, room},
        {since, cache_},
        {since, "", room},
        {since, cache_, "lots"},
        {"--used-until=1", cache_, room}}) {
    ASSERT_OK_AND_ASSIGN(ScriptOutcome refused, RunScript(program, misuse));
    EXPECT_EQ(refused.exit_code, 2) << misuse.front();
  }
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                       RunScript(program, {since, cache_, room}));
  EXPECT_EQ(run.exit_code, 0) << run.output;
  EXPECT_TRUE(Has("ac", 'N'));
  EXPECT_FALSE(Has("ac", 'O'));
}

// A job that takes its builds from elsewhere saves its tests' results alone:
// the blob a build and a test both name stays for the test.
TEST_F(TrimDiskCacheTest, OfTestResultsAloneEveryOtherActionGoes) {
  Blob('t', kSmall);
  PathAction('T', "bazel-out/k8/testlogs/a/test.log", 't', 0);
  Blob('s', kSmall);
  PathAction('S', "bazel-out/k8/testlogs/b/test.xml", 's', 0);
  PathAction('U', "bazel-out/k8/bin/b/same", 's', 1);
  Blob('b', kSmall);
  PathAction('B', "bazel-out/k8/bin/testlogs.o", 'b', 1);
  FileAction('N', 'b', 1);
  ASSERT_OK_AND_ASSIGN(TrimDiskCacheReport report,
                       TrimDiskCache(cache_, kLarge * unit_, 0,
                                     TrimDiskCacheKeeps::kTestResults));
  EXPECT_EQ(report.kept_actions, 2);
  EXPECT_EQ(report.removed_actions, 3);
  EXPECT_TRUE(Has("ac", 'T') && Has("cas", 't'));
  EXPECT_TRUE(Has("ac", 'S') && Has("cas", 's'));
  EXPECT_FALSE(Has("ac", 'U') || Has("ac", 'B') || Has("ac", 'N') ||
               Has("cas", 'b'));
}

TEST_F(TrimDiskCacheTest, TheProgramKeepsTestResultsAlone) {
  std::string program = ScriptPathFromEnv("TRIM_DISK_CACHE");
  Blob('t', kSmall);
  PathAction('T', "bazel-out/k8/testlogs/a/test.log", 't', 0);
  Blob('b', kSmall);
  PathAction('B', "bazel-out/k8/bin/b", 'b', 0);
  std::string room = absl::StrCat(kLarge * unit_);
  ASSERT_OK_AND_ASSIGN(
      ScriptOutcome refused,
      RunScript(program, {"--test-results", "--used-since=x", cache_, room}));
  EXPECT_EQ(refused.exit_code, 2);
  EXPECT_TRUE(Has("ac", 'B'));
  ASSERT_OK_AND_ASSIGN(
      ScriptOutcome run,
      RunScript(program, {"--test-results", "--used-since=1", cache_, room}));
  EXPECT_EQ(run.exit_code, 0) << run.output;
  EXPECT_TRUE(Has("ac", 'T'));
  EXPECT_FALSE(Has("ac", 'B'));
}

// The program: arguments are required, the limit is a number, and a trim
// prints what it kept.
TEST_F(TrimDiskCacheTest, TheProgramTrimsAndRefusesMisuse) {
  std::string program = ScriptPathFromEnv("TRIM_DISK_CACHE");
  ASSERT_OK_AND_ASSIGN(ScriptOutcome none, RunScript(program, {}));
  EXPECT_EQ(none.exit_code, 2);
  ASSERT_OK_AND_ASSIGN(ScriptOutcome lots,
                       RunScript(program, {cache_, "lots"}));
  EXPECT_EQ(lots.exit_code, 2);
  ASSERT_OK_AND_ASSIGN(ScriptOutcome blank, RunScript(program, {"", "10"}));
  EXPECT_EQ(blank.exit_code, 2);
  ASSERT_OK_AND_ASSIGN(ScriptOutcome negative,
                       RunScript(program, {cache_, "-1"}));
  EXPECT_EQ(negative.exit_code, 2);
  Blob('a', kSmall);
  FileAction('A', 'a', 0);
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                       RunScript(program, {cache_, absl::StrCat(unit_)}));
  EXPECT_EQ(run.exit_code, 0) << run.output;
  EXPECT_THAT(run.output, ::testing::HasSubstr("removed 1 actions, 2 files"));
  EXPECT_FALSE(Has("ac", 'A'));
  // A cache it cannot read fails the trim.
  Write(absl::StrCat(cache_, "/unreadable/ac"), "x", kJan1);
  ASSERT_OK_AND_ASSIGN(
      ScriptOutcome failed,
      RunScript(program, {absl::StrCat(cache_, "/unreadable"), "1"}));
  EXPECT_EQ(failed.exit_code, 1);
}

}  // namespace
}  // namespace dcfs
