// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The shape keys of observed.h on hand-built messages, and the form of the
// checked-in table (guest/observed_shapes.txt). The kernels' own requests are
// checked in guest/kernel_facts_fuse_requests_test.cc.
#include "test/qemu/guest/observed.h"

#include <linux/fuse.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

// A message of `opcode` with `body`, its header's len the true one unless
// `header_len` says otherwise. The unique, the ids and the node are made up:
// no key may hold them.
std::string Message(uint32_t opcode, std::string_view body,
                    size_t header_len = 0) {
  fuse_in_header header = {};
  header.len = static_cast<uint32_t>(header_len != 0
                                         ? header_len
                                         : sizeof(header) + body.size());
  header.opcode = opcode;
  header.unique = 0x1234567;
  header.nodeid = 77;
  header.uid = 1000;
  header.gid = 1001;
  header.pid = 4242;
  std::string bytes(reinterpret_cast<const char *>(&header), sizeof(header));
  bytes.append(body);
  return bytes;
}

template <typename T>
std::string Bytes(const T &value) {
  return std::string(reinterpret_cast<const char *>(&value), sizeof(value));
}

std::string Zeros(size_t size) { return std::string(size, '\0'); }

TEST(ShapeKeyTest, AFixedBodyIsItsLength) {
  EXPECT_EQ(ShapeKey(Message(FUSE_GETATTR, Zeros(sizeof(fuse_getattr_in)))),
            "GETATTR len=16");
  EXPECT_EQ(ShapeKey(Message(FUSE_READ, Zeros(sizeof(fuse_read_in)))),
            "READ len=40");
  EXPECT_EQ(ShapeKey(Message(FUSE_STATFS, "")), "STATFS len=0");
  EXPECT_EQ(ShapeKey(Message(FUSE_COPY_FILE_RANGE_64,
                             Zeros(sizeof(fuse_copy_file_range_in)))),
            "COPY_FILE_RANGE_64 len=64");
}

TEST(ShapeKeyTest, AFixedBodyOfOtherLengthIsAnotherShape) {
  EXPECT_NE(ShapeKey(Message(FUSE_READ, Zeros(sizeof(fuse_read_in) + 8))),
            ShapeKey(Message(FUSE_READ, Zeros(sizeof(fuse_read_in)))));
}

TEST(ShapeKeyTest, NamesAreCountedNotMeasured) {
  EXPECT_EQ(ShapeKey(Message(FUSE_LOOKUP, std::string("f\0", 2))),
            "LOOKUP fixed=0 cstr=1");
  EXPECT_EQ(ShapeKey(Message(FUSE_LOOKUP, std::string("a-longer-name\0", 14))),
            "LOOKUP fixed=0 cstr=1");
  EXPECT_EQ(ShapeKey(Message(FUSE_SYMLINK, std::string("ln\0target\0", 10))),
            "SYMLINK fixed=0 cstr=2");
  EXPECT_EQ(ShapeKey(Message(FUSE_MKDIR, Zeros(sizeof(fuse_mkdir_in)) +
                                             std::string("dd\0", 3))),
            "MKDIR fixed=8 cstr=1");
  EXPECT_EQ(ShapeKey(Message(FUSE_RENAME2, Zeros(sizeof(fuse_rename2_in)) +
                                               std::string("a\0bb\0", 5))),
            "RENAME2 fixed=16 cstr=2");
  EXPECT_EQ(ShapeKey(Message(FUSE_TMPFILE, Zeros(sizeof(fuse_create_in)) +
                                               std::string("x\0", 2))),
            "TMPFILE fixed=16 cstr=1");
}

TEST(ShapeKeyTest, ANameWithoutItsNulOrAnExtraStringIsUnclassified) {
  EXPECT_EQ(ShapeKey(Message(FUSE_LOOKUP, "f")), "LOOKUP len=1 unclassified");
  EXPECT_EQ(ShapeKey(Message(FUSE_LOOKUP, std::string("f\0g\0", 4))),
            "LOOKUP len=4 unclassified");
  EXPECT_EQ(ShapeKey(Message(FUSE_MKDIR, Zeros(3))),
            "MKDIR len=3 unclassified");
}

TEST(ShapeKeyTest, AWriteIsItsStructAndTheSizeItNames) {
  fuse_write_in in = {};
  in.size = 5;
  EXPECT_EQ(ShapeKey(Message(FUSE_WRITE, Bytes(in) + "hello")),
            "WRITE fixed=40 rest == fuse_write_in.size");
  // The user's data may be any length: the key does not hold it.
  in.size = 1;
  EXPECT_EQ(ShapeKey(Message(FUSE_WRITE, Bytes(in) + "h")),
            "WRITE fixed=40 rest == fuse_write_in.size");
  in.size = 6;
  EXPECT_EQ(ShapeKey(Message(FUSE_WRITE, Bytes(in) + "hello")),
            "WRITE len=45 unclassified");
}

TEST(ShapeKeyTest, AnIoctlIsItsStructAndTheInputSizeItNames) {
  fuse_ioctl_in in = {};
  in.in_size = 4;
  EXPECT_EQ(ShapeKey(Message(FUSE_IOCTL, Bytes(in) + "abcd")),
            "IOCTL fixed=32 rest == fuse_ioctl_in.in_size");
  in.in_size = 0;
  EXPECT_EQ(ShapeKey(Message(FUSE_IOCTL, Bytes(in))),
            "IOCTL fixed=32 rest == fuse_ioctl_in.in_size");
}

TEST(ShapeKeyTest, ABatchForgetIsItsCountOfSixteenByteEntries) {
  fuse_batch_forget_in in = {};
  in.count = 2;
  EXPECT_EQ(ShapeKey(Message(FUSE_BATCH_FORGET, Bytes(in) + Zeros(32))),
            "BATCH_FORGET fixed=8 rest == fuse_batch_forget_in.count*16");
  EXPECT_EQ(ShapeKey(Message(FUSE_BATCH_FORGET, Bytes(in) + Zeros(16))),
            "BATCH_FORGET len=24 unclassified");
}

TEST(ShapeKeyTest, ASetxattrIsItsStructANameAndTheSizeItNames) {
  fuse_setxattr_in in = {};
  in.size = 1;
  // Eight bytes of struct (FUSE_COMPAT_SETXATTR_IN_SIZE), sent until
  // FUSE_SETXATTR_EXT is granted, or the whole sixteen.
  EXPECT_EQ(ShapeKey(Message(FUSE_SETXATTR,
                             Bytes(in).substr(0, 8) +
                                 std::string("user.k\0v", 8))),
            "SETXATTR fixed=8 cstr=1 rest == fuse_setxattr_in.size");
  EXPECT_EQ(ShapeKey(Message(FUSE_SETXATTR,
                             Bytes(in) + std::string("user.k\0v", 8))),
            "SETXATTR fixed=16 cstr=1 rest == fuse_setxattr_in.size");
  EXPECT_EQ(ShapeKey(Message(FUSE_SETXATTR, Zeros(7))),
            "SETXATTR len=7 unclassified");
}

TEST(ShapeKeyTest, AnOpcodeWithNoKnownStructureIsUnclassified) {
  EXPECT_EQ(ShapeKey(Message(FUSE_GETLK, Zeros(48))), "GETLK len=48 unclassified");
  EXPECT_EQ(ShapeKey(Message(4321, Zeros(3))), "OPCODE-4321 len=3 unclassified");
}

TEST(ShapeKeyTest, AHeaderThatDisagreesWithTheReadIsUnclassified) {
  std::string message = Message(FUSE_GETATTR, Zeros(sizeof(fuse_getattr_in)),
                                sizeof(fuse_in_header) + 99);
  EXPECT_EQ(ShapeKey(message), "GETATTR header.len!=read unclassified");
}

TEST(ShapeKeyTest, LessThanAHeaderIsUnclassified) {
  EXPECT_EQ(ShapeKey(std::string(sizeof(fuse_in_header) - 1, '\0')),
            "unclassified");
  EXPECT_EQ(ShapeKey(""), "unclassified");
}

TEST(ShapeKeyTest, NoIdOwnerOrUniqueChangesTheKey) {
  std::string first = Message(FUSE_OPEN, Zeros(sizeof(fuse_open_in)));
  std::string second = first;
  fuse_in_header header = {};
  std::memcpy(&header, second.data(), sizeof(header));
  header.unique += 8;
  header.nodeid += 1;
  header.uid = 0;
  header.gid = 0;
  header.pid = 1;
  std::memcpy(second.data(), &header, sizeof(header));
  EXPECT_EQ(ShapeKey(first), ShapeKey(second));
}

constexpr std::string_view kTableText =
    "# a header\n"
    "\n"
    "kernel 6.12.122\n"
    "GETATTR len=16\n"
    "LOOKUP fixed=0 cstr=1\n"
    "kernel 6.18.68\n"
    "GETATTR len=16\n"
    "kernel 7.3.9\n"
    "GETATTR len=16\n"
    "LOOKUP fixed=0 cstr=1\n";

TEST(ShapeTableTest, ParsesBlocksOfSortedKeys) {
  ASSERT_OK_AND_ASSIGN(ShapeTable table, ParseShapeTable(kTableText));
  EXPECT_THAT(table.at("6.12.122"),
              ::testing::ElementsAre("GETATTR len=16", "LOOKUP fixed=0 cstr=1"));
  EXPECT_THAT(table.at("6.18.68"), ::testing::ElementsAre("GETATTR len=16"));
  EXPECT_THAT(MissingReleases(table), IsEmpty());
}

TEST(ShapeTableTest, RefusesWhatIsNotSortedOrIsRepeated) {
  EXPECT_THAT(ParseShapeTable("kernel 6.12.122\nB len=1\nA len=1\n"),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("sorted")));
  EXPECT_THAT(ParseShapeTable("kernel 6.12.122\nA len=1\nA len=1\n"),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("twice")));
  EXPECT_THAT(ParseShapeTable("kernel 7.3.9\nkernel 6.12.122\n"),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("sorted")));
  EXPECT_THAT(ParseShapeTable("A len=1\n"),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("before the first kernel")));
}

TEST(ShapeTableTest, SaysWhichPinnedReleaseHasNoBlock) {
  ASSERT_OK_AND_ASSIGN(ShapeTable table,
                       ParseShapeTable("kernel 6.12.122\nA len=1\n"));
  EXPECT_THAT(MissingReleases(table), HasSubstr("6.18.68"));
  EXPECT_THAT(MissingReleases(table), HasSubstr("7.3.9"));
  EXPECT_THAT(MissingReleases(table), Not(HasSubstr("6.12.122")));
}

TEST(ShapeTableTest, RenderingThenParsingGivesTheTableBack) {
  ASSERT_OK_AND_ASSIGN(ShapeTable table, ParseShapeTable(kTableText));
  ASSERT_OK_AND_ASSIGN(ShapeTable again,
                       ParseShapeTable(RenderTable("# h\n", table)));
  EXPECT_EQ(table, again);
}

TEST(ShapeTableTest, BlocksAreTakenFromALogThatPrefixesItsLines) {
  ShapeSet keys = {"GETATTR len=16", "LOOKUP fixed=0 cstr=1"};
  std::string log =
      absl::StrCat("noise\n[   1.0] ", kBlockBegin, " 6.18.68\n[   1.1] ",
                   "GETATTR len=16\n[   1.2] LOOKUP fixed=0 cstr=1\n[   1.3] ",
                   kBlockEnd, "\nmore noise\n");
  ASSERT_OK_AND_ASSIGN(ShapeTable table, ExtractBlocks(log));
  EXPECT_EQ(table.at("6.18.68"), keys);
  EXPECT_THAT(ExtractBlocks("nothing\n"),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST(ShapeTableTest, ACompareNamesTheKeysThatDifferAndTheFix) {
  ASSERT_OK_AND_ASSIGN(ShapeTable table, ParseShapeTable(kTableText));
  EXPECT_EQ(CompareToTable("6.18.68", table.at("6.18.68"), table), "");
  std::string diff = CompareToTable(
      "6.18.68", {"GETATTR len=16", "OPEN len=8"}, table);
  EXPECT_THAT(diff, HasSubstr("+ OPEN len=8"));
  EXPECT_THAT(diff, Not(HasSubstr("- GETATTR")));
  EXPECT_THAT(diff, HasSubstr("fix: regenerate with: "));
  std::string gone = CompareToTable("6.12.122", {"GETATTR len=16"}, table);
  EXPECT_THAT(gone, HasSubstr("- LOOKUP fixed=0 cstr=1"));
  EXPECT_THAT(CompareToTable("6.99.1", {}, table), HasSubstr("no block"));
}

TEST(ShapeTableTest, TheDifferencesBetweenKernelsAreListedPerKey) {
  ASSERT_OK_AND_ASSIGN(ShapeTable table, ParseShapeTable(kTableText));
  std::string differences = KernelDifferences(table);
  EXPECT_THAT(differences, HasSubstr("LOOKUP fixed=0 cstr=1: 6.12.122 7.3.9"));
  EXPECT_THAT(differences, Not(HasSubstr("GETATTR")));
}

// The checked-in table: the form of it, and, for information, where the
// kernels differ. It does not judge what a kernel sent: the guest test does.
TEST(ObservedShapesFileTest, HasTheThreePinnedKernelsInSortedForm) {
  ASSERT_OK_AND_ASSIGN(
      std::string text,
      ReadFileToString(absl::StrCat(TestEnvironmentValue("TEST_SRCDIR"),
                                    "/_main/test/qemu/guest/",
                                    "observed_shapes.txt")));
  ASSERT_OK_AND_ASSIGN(ShapeTable table, ParseShapeTable(text));
  EXPECT_THAT(MissingReleases(table), IsEmpty());
  for (const auto &[release, keys] : table) {
    EXPECT_FALSE(keys.empty()) << release;
  }
  std::cout << "keys the kernels do not all send:\n"
            << KernelDifferences(table) << std::endl;
}

}  // namespace
}  // namespace dcfs
