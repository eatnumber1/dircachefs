// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The disk images of uml_runner (uml_images.h, row F1540), made by the real
// mke2fs: what two formats of a pinned ext4 share, and what a copy keeps. How
// xfs and btrfs differ from run to run is a measurement (test/qemu/README.md),
// not a test.
//   uml_images_test --mke2fs P --mke2fs-conf P --mkfs-xfs-options W
#include "test/qemu/uml_images.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/seeded_uuid.h"
#include "test/qemu/uml_verdict.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

absl::NoDestructor<UmlMkfsTools> g_tools;

constexpr char kSeed[] = "1234abcd";
constexpr std::uint64_t kMiB = std::uint64_t{1} << 20;
constexpr std::uint64_t kExt4Bytes = 16 * kMiB;
constexpr std::uint64_t kXfsBytes = 320 * kMiB;
constexpr std::uint64_t kRawBytes = 8 * kMiB;
constexpr std::size_t kUuidChars = 36;
constexpr std::size_t kVersionChar = 14;
constexpr std::size_t kVariantChar = 19;
constexpr std::size_t kPinWords = 4;
constexpr std::uint64_t kBlockBytes = 512;
constexpr std::string_view kReadOnlyFile = "disk";
constexpr mode_t kOwnerReadOnly = S_IRUSR;

// Whether the files are the same bytes. Not EXPECT_EQ of their contents: a
// failure would print two images of megabytes.
bool SameBytes(const std::string &first, const std::string &second) {
  absl::StatusOr<std::string> first_bytes = ReadFileToString(first);
  absl::StatusOr<std::string> second_bytes = ReadFileToString(second);
  return first_bytes.ok() && second_bytes.ok() && *first_bytes == *second_bytes;
}

std::string PathOf(std::string_view name) {
  return absl::StrCat(::testing::TempDir(), "/", name);
}

absl::StatusOr<struct stat> StatOf(const std::string &path) {
  return BackingFstatat(DirFd::kCwd, path);
}

UmlDisk DiskOf(std::string_view fstype, std::uint64_t bytes,
               char letter = 'a') {
  return UmlDisk{.letter = letter,
                 .fstype = std::string(fstype),
                 .bytes = bytes,
                 .mkfs_options = {}};
}

// The image of `disk` made at `path`; the test fails when it cannot be made.
void Make(const UmlDisk &disk, const std::string &path, std::string_view seed) {
  std::string problem = UmlMakeImage(*g_tools, {}, disk, path, seed);
  ASSERT_THAT(problem, IsEmpty());
}

TEST(UmlSeededUuidTest, ItIsAUuidThatDependsOnItsWholeInput) {
  std::string uuid = UmlSeededUuid("1234", 'a', "uuid");
  EXPECT_EQ(uuid.size(), kUuidChars);
  EXPECT_EQ(uuid[kVersionChar], '4');
  EXPECT_THAT(std::string("89ab"),
              HasSubstr(std::string(1, uuid[kVariantChar])));
  EXPECT_EQ(uuid, UmlSeededUuid("1234", 'a', "uuid"));
  EXPECT_NE(uuid, UmlSeededUuid("1235", 'a', "uuid"));
  EXPECT_NE(uuid, UmlSeededUuid("1234", 'b', "uuid"));
  EXPECT_NE(uuid, UmlSeededUuid("1234", 'a', "hash_seed"));
}

TEST(UmlExt4PinsTest, AnEmptySeedPinsNothing) {
  EXPECT_THAT(UmlExt4Pins("", 'a'), IsEmpty());
  std::vector<std::string> pins = UmlExt4Pins("1234", 'a');
  ASSERT_EQ(pins.size(), kPinWords);
  EXPECT_EQ(pins[0], "-U");
  EXPECT_EQ(pins[1], UmlSeededUuid("1234", 'a', "uuid"));
  EXPECT_EQ(pins[2], "-E");
  EXPECT_EQ(pins[3], absl::StrCat("hash_seed=",
                                  UmlSeededUuid("1234", 'a', "hash_seed")));
}

// What the pins are for: two formats of one disk of one seed are the same
// bytes.
TEST(UmlMakeImageTest, ASeededExt4IsTheSameBytesEachTime) {
  UmlDisk disk = DiskOf("ext4", kExt4Bytes);
  Make(disk, PathOf("ext4_seeded_1.img"), kSeed);
  Make(disk, PathOf("ext4_seeded_2.img"), kSeed);
  EXPECT_TRUE(
      SameBytes(PathOf("ext4_seeded_1.img"), PathOf("ext4_seeded_2.img")));
}

TEST(UmlMakeImageTest, TwoDisksOfOneSeedDiffer) {
  Make(DiskOf("ext4", kExt4Bytes, 'a'), PathOf("ext4_disk_a.img"), kSeed);
  Make(DiskOf("ext4", kExt4Bytes, 'b'), PathOf("ext4_disk_b.img"), kSeed);
  EXPECT_FALSE(SameBytes(PathOf("ext4_disk_a.img"), PathOf("ext4_disk_b.img")));
}

// Without a seed the host's UUID and clock go in: the pins are what makes the
// seeded case equal.
TEST(UmlMakeImageTest, AnUnseededExt4DiffersEachTime) {
  UmlDisk disk = DiskOf("ext4", kExt4Bytes);
  Make(disk, PathOf("ext4_unseeded_1.img"), "");
  Make(disk, PathOf("ext4_unseeded_2.img"), "");
  EXPECT_FALSE(
      SameBytes(PathOf("ext4_unseeded_1.img"), PathOf("ext4_unseeded_2.img")));
}

TEST(UmlMakeImageTest, ARawDiskIsAllHole) {
  UmlDisk disk = DiskOf("raw", kRawBytes);
  Make(disk, PathOf("raw.img"), kSeed);
  ASSERT_OK_AND_ASSIGN(struct stat info, StatOf(PathOf("raw.img")));
  EXPECT_EQ(static_cast<std::uint64_t>(info.st_size), kRawBytes);
  EXPECT_EQ(info.st_blocks, 0);
}

TEST(UmlMakeImageTest, AnXfsDiskWithoutItsOptionsIsRefused) {
  UmlMkfsTools without = *g_tools;
  without.mkfs_xfs_options = "";
  EXPECT_THAT(UmlMakeImage(without, {}, DiskOf("xfs", kXfsBytes),
                           PathOf("xfs_refused.img"), kSeed),
              HasSubstr("--mkfs-xfs-options"));
}

TEST(UmlMakeImageTest, AnUnknownFstypeIsRefused) {
  EXPECT_THAT(UmlMakeImage(*g_tools, {}, DiskOf("zfs", kExt4Bytes),
                           PathOf("zfs.img"), kSeed),
              HasSubstr("unknown fstype 'zfs'"));
}

// The point of the row: boots of one test start from one image (the path
// the runner takes for every file system, whose mkfs no option can make
// repeatable: uml_images.h).
TEST(UmlCopySparseImageTest, EachBootsCopyIsTheFormattedImageAndStaysSparse) {
  UmlDisk disk = DiskOf("ext4", kExt4Bytes);
  std::string master = PathOf("master_ext4.img");
  std::string boot1 = PathOf("boot1_ext4.img");
  std::string boot2 = PathOf("boot2_ext4.img");
  Make(disk, master, kSeed);
  ASSERT_THAT(UmlCopySparseImage(master, boot1), IsEmpty());
  ASSERT_THAT(UmlCopySparseImage(master, boot2), IsEmpty());
  EXPECT_TRUE(SameBytes(boot1, master));
  EXPECT_TRUE(SameBytes(boot2, master));
  ASSERT_OK_AND_ASSIGN(struct stat info, StatOf(boot1));
  EXPECT_EQ(static_cast<std::uint64_t>(info.st_size), disk.bytes);
  EXPECT_LT(static_cast<std::uint64_t>(info.st_blocks) * kBlockBytes,
            disk.bytes / 2)
      << "the copy is not sparse";
  EXPECT_NE(info.st_mode & S_IWUSR, 0u);
}

TEST(UmlCopySparseImageTest, AMissingSourceFailsAndSays) {
  EXPECT_THAT(UmlCopySparseImage(PathOf("no_such.img"), PathOf("out.img")),
              HasSubstr("cannot copy the image"));
}

TEST(UmlCopySparseImageTest, AMissingDestinationDirectoryFailsAndSays) {
  Make(DiskOf("raw", kRawBytes), PathOf("copy_src.img"), "");
  EXPECT_THAT(UmlCopySparseImage(PathOf("copy_src.img"), PathOf("no/dir/out")),
              HasSubstr("cannot copy the image"));
}

TEST(UmlCopySparseImageTest, ACopyOfAReadOnlySourceIsWritable) {
  std::string from = PathOf("readonly.img");
  ASSERT_THAT(WriteStringToFile(from, kReadOnlyFile), IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::kCwd, from, kOwnerReadOnly, 0), IsOk());
  std::string to = PathOf("readonly_copy.img");
  ASSERT_THAT(UmlCopySparseImage(from, to), IsEmpty());
  ASSERT_OK_AND_ASSIGN(std::string text, ReadFileToString(to));
  EXPECT_EQ(text, kReadOnlyFile);
  ASSERT_OK_AND_ASSIGN(struct stat info, StatOf(to));
  EXPECT_NE(info.st_mode & S_IWUSR, 0u);
}

TEST(UmlCopySparseImageTest, AFileWithDataAfterAHoleKeepsBoth) {
  std::string from = PathOf("holey.img");
  ASSERT_THAT(WriteStringToFile(from, "head"), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor file,
                       BackingOpenat(DirFd::kCwd, from, O_WRONLY));
  ASSERT_THAT(BackingPwrite(file, "tail", 4, 10 * kMiB), IsOk());
  std::string to = PathOf("holey_copy.img");
  ASSERT_THAT(UmlCopySparseImage(from, to), IsEmpty());
  EXPECT_TRUE(SameBytes(to, from));
  ASSERT_OK_AND_ASSIGN(struct stat info, StatOf(to));
  EXPECT_LT(static_cast<std::uint64_t>(info.st_blocks) * kBlockBytes, kMiB);
}

}  // namespace
}  // namespace dcfs

int main(int argc, char **argv) {
  ::testing::InitGoogleTest(&argc, argv);
  std::span<char *> args = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  for (size_t index = 1; index + 1 < args.size(); index += 2) {
    std::string_view name = args[index];
    std::string value = args[index + 1];
    if (name == "--mke2fs") dcfs::g_tools->mke2fs = value;
    if (name == "--mke2fs-conf") dcfs::g_tools->mke2fs_conf = value;
    if (name == "--mkfs-xfs-options") dcfs::g_tools->mkfs_xfs_options = value;
  }
  return RUN_ALL_TESTS();
}
