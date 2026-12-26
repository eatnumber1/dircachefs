// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The shape keys of observed.h on hand-built messages, and the form of the
// checked-in table (guest/observed_shapes.txt). The kernels' own requests are
// checked in guest/kernel_facts_fuse_requests_test.cc.
#include "test/qemu/guest/observed.h"

#include <linux/fuse.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/test_environment_value.h"

namespace dcfs {
namespace {

using ::absl_testing::StatusIs;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

// The ids a message of these tests carries, made up: no key may hold them.
constexpr uint64_t kUnique = 0x1234567;
constexpr uint64_t kNode = 77;
constexpr uint32_t kUid = 1000;
constexpr uint32_t kGid = 1001;
constexpr uint32_t kPid = 4242;
// An opcode that is none of the header's, and a header len that is not the
// message's.
constexpr uint32_t kNoSuchOpcode = 4321;
constexpr size_t kLenError = 99;
constexpr std::string_view kHello = "hello";
// A struct that grew by this much, and ids that changed by it.
constexpr size_t kGrowth = 8;
// A body too short for its struct (MKDIR's is 8), and an unknown opcode's.
constexpr size_t kShort = 3;
constexpr size_t kCompatSetxattrSize = FUSE_COMPAT_SETXATTR_IN_SIZE;

template <typename T>
std::string Bytes(const T &value) {
  return {reinterpret_cast<const char *>(&value), sizeof(value)};
}

// A message of `opcode` with `body`, its header's len the true one unless
// `header_len` says otherwise. The unique, the ids and the node are made up:
// no key may hold them.
std::string Message(uint32_t opcode, std::string_view body,
                    size_t header_len = 0) {
  fuse_in_header header = {};
  header.len = static_cast<uint32_t>(
      header_len != 0 ? header_len : sizeof(header) + body.size());
  header.opcode = opcode;
  header.unique = kUnique;
  header.nodeid = kNode;
  header.uid = kUid;
  header.gid = kGid;
  header.pid = kPid;
  std::string bytes = Bytes(header);
  bytes.append(body);
  return bytes;
}

// Each of `names` and its NUL.
std::string Names(std::initializer_list<std::string_view> names) {
  std::string text;
  for (std::string_view name : names) {
    text.append(name);
    text.push_back('\0');
  }
  return text;
}

std::string Zeros(size_t size) {
  std::string zeros;
  zeros.resize(size);
  return zeros;
}

TEST(ShapeKeyTest, AFixedBodyIsItsLength) {
  EXPECT_EQ(ShapeKey(Message(FUSE_GETATTR, Zeros(sizeof(fuse_getattr_in)))),
            "GETATTR len=16");
  EXPECT_EQ(ShapeKey(Message(FUSE_READ, Zeros(sizeof(fuse_read_in)))),
            "READ len=40");
  EXPECT_EQ(ShapeKey(Message(FUSE_STATFS, "")), "STATFS len=0");
  EXPECT_EQ(ShapeKey(Message(FUSE_COPY_FILE_RANGE_64,
                             Zeros(sizeof(fuse_copy_file_range_in)))),
            "COPY_FILE_RANGE_64 len=56");
}

TEST(ShapeKeyTest, AFixedBodyOfOtherLengthIsAnotherShape) {
  EXPECT_NE(ShapeKey(Message(FUSE_READ, Zeros(sizeof(fuse_read_in) + kGrowth))),
            ShapeKey(Message(FUSE_READ, Zeros(sizeof(fuse_read_in)))));
}

TEST(ShapeKeyTest, NamesAreCountedNotMeasured) {
  EXPECT_EQ(ShapeKey(Message(FUSE_LOOKUP, Names({"f"}))),
            "LOOKUP fixed=0 cstr=1");
  EXPECT_EQ(ShapeKey(Message(FUSE_LOOKUP, Names({"a-longer-name"}))),
            "LOOKUP fixed=0 cstr=1");
  EXPECT_EQ(ShapeKey(Message(FUSE_SYMLINK, Names({"ln", "target"}))),
            "SYMLINK fixed=0 cstr=2");
  EXPECT_EQ(ShapeKey(Message(FUSE_MKDIR,
                             Zeros(sizeof(fuse_mkdir_in)) + Names({"dd"}))),
            "MKDIR fixed=8 cstr=1");
  EXPECT_EQ(ShapeKey(Message(FUSE_RENAME2, Zeros(sizeof(fuse_rename2_in)) +
                                               Names({"a", "bb"}))),
            "RENAME2 fixed=16 cstr=2");
  EXPECT_EQ(ShapeKey(Message(FUSE_TMPFILE,
                             Zeros(sizeof(fuse_create_in)) + Names({"x"}))),
            "TMPFILE fixed=16 cstr=1");
}

TEST(ShapeKeyTest, ANameWithoutItsNulOrAnExtraStringIsUnclassified) {
  EXPECT_EQ(ShapeKey(Message(FUSE_LOOKUP, "f")), "LOOKUP len=1 unclassified");
  EXPECT_EQ(ShapeKey(Message(FUSE_LOOKUP, Names({"f", "g"}))),
            "LOOKUP len=4 unclassified");
  EXPECT_EQ(ShapeKey(Message(FUSE_MKDIR, Zeros(kShort))),
            "MKDIR len=3 unclassified");
}

TEST(ShapeKeyTest, AWriteIsItsStructAndTheSizeItNames) {
  fuse_write_in in = {};
  in.size = kHello.size();
  EXPECT_EQ(ShapeKey(Message(FUSE_WRITE, Bytes(in) + std::string(kHello))),
            "WRITE fixed=40 rest == fuse_write_in.size");
  // The user's data may be any length: the key does not hold it.
  in.size = 1;
  EXPECT_EQ(ShapeKey(Message(FUSE_WRITE, Bytes(in) + "h")),
            "WRITE fixed=40 rest == fuse_write_in.size");
  in.size = kHello.size() + 1;
  EXPECT_EQ(ShapeKey(Message(FUSE_WRITE, Bytes(in) + std::string(kHello))),
            "WRITE len=45 unclassified");
}

TEST(ShapeKeyTest, AnIoctlIsItsStructAndTheInputSizeItNames) {
  fuse_ioctl_in in = {};
  in.in_size = kHello.size();
  EXPECT_EQ(ShapeKey(Message(FUSE_IOCTL, Bytes(in) + std::string(kHello))),
            "IOCTL fixed=32 rest == fuse_ioctl_in.in_size");
  in.in_size = 0;
  EXPECT_EQ(ShapeKey(Message(FUSE_IOCTL, Bytes(in))),
            "IOCTL fixed=32 rest == fuse_ioctl_in.in_size");
}

TEST(ShapeKeyTest, ABatchForgetIsItsCountOfSixteenByteEntries) {
  fuse_batch_forget_in in = {};
  in.count = 2;
  EXPECT_EQ(ShapeKey(Message(FUSE_BATCH_FORGET,
                             Bytes(in) + Zeros(2 * sizeof(fuse_forget_one)))),
            "BATCH_FORGET fixed=8 rest == fuse_batch_forget_in.count*16");
  EXPECT_EQ(ShapeKey(Message(FUSE_BATCH_FORGET,
                             Bytes(in) + Zeros(sizeof(fuse_forget_one)))),
            "BATCH_FORGET len=24 unclassified");
}

TEST(ShapeKeyTest, ASetxattrIsItsStructANameAndTheSizeItNames) {
  fuse_setxattr_in in = {};
  in.size = 1;
  // Eight bytes of struct (FUSE_COMPAT_SETXATTR_IN_SIZE), sent until
  // FUSE_SETXATTR_EXT is granted, or the whole sixteen.
  EXPECT_EQ(
      ShapeKey(Message(FUSE_SETXATTR, Bytes(in).substr(0, kCompatSetxattrSize) +
                                          Names({"user.k"}) + "v")),
      "SETXATTR fixed=8 cstr=1 rest == fuse_setxattr_in.size");
  EXPECT_EQ(
      ShapeKey(Message(FUSE_SETXATTR, Bytes(in) + Names({"user.k"}) + "v")),
      "SETXATTR fixed=16 cstr=1 rest == fuse_setxattr_in.size");
  EXPECT_EQ(ShapeKey(Message(FUSE_SETXATTR, Zeros(kCompatSetxattrSize - 1))),
            "SETXATTR len=7 unclassified");
}

TEST(ShapeKeyTest, AnOpcodeWithNoKnownStructureIsUnclassified) {
  EXPECT_EQ(ShapeKey(Message(FUSE_GETLK, Zeros(sizeof(fuse_lk_in)))),
            "GETLK len=48 unclassified");
  EXPECT_EQ(ShapeKey(Message(kNoSuchOpcode, Zeros(kShort))),
            absl::StrCat("OPCODE-", kNoSuchOpcode, " len=3 unclassified"));
}

TEST(ShapeKeyTest, AHeaderThatDisagreesWithTheReadIsUnclassified) {
  std::string message = Message(FUSE_GETATTR, Zeros(sizeof(fuse_getattr_in)),
                                sizeof(fuse_in_header) + kLenError);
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
  fuse_in_header header = Load<fuse_in_header>(std::span<const char>(second));
  header.unique += kGrowth;
  header.nodeid += 1;
  header.uid = 0;
  header.gid = 0;
  header.pid = 1;
  Store(std::span<char>(second), header);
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
  EXPECT_THAT(
      table.at("6.12.122"),
      ::testing::ElementsAre("GETATTR len=16", "LOOKUP fixed=0 cstr=1"));
  EXPECT_THAT(table.at("6.18.68"), ::testing::ElementsAre("GETATTR len=16"));
  EXPECT_THAT(MissingReleases(table), IsEmpty());
}

TEST(ShapeTableTest, RefusesWhatIsNotSortedOrIsRepeated) {
  EXPECT_THAT(
      ParseShapeTable("kernel 6.12.122\nB len=1\nA len=1\n"),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("sorted")));
  EXPECT_THAT(ParseShapeTable("kernel 6.12.122\nA len=1\nA len=1\n"),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("twice")));
  EXPECT_THAT(
      ParseShapeTable("kernel 7.3.9\nkernel 6.12.122\n"),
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
      absl::StrCat("noise\n[   1.0] ", kBlockBegin, " 6.18.68 ", kVerdictPassed,
                   "\n[   1.1] GETATTR len=16\n[   1.2] LOOKUP fixed=0 "
                   "cstr=1\n[   1.3] ",
                   kBlockEnd, "\nmore noise\n");
  ASSERT_OK_AND_ASSIGN(ShapeTable table, ExtractBlocks(log));
  EXPECT_EQ(table.at("6.18.68"), keys);
  EXPECT_THAT(ExtractBlocks("nothing\n"),
              StatusIs(absl::StatusCode::kNotFound));
}

// A block as the guest prints it.
std::string Block(std::string_view release, std::string_view verdict,
                  std::string_view keys, bool terminated = true) {
  return absl::StrCat(kBlockBegin, " ", release, " ", verdict, "\n", keys,
                      terminated ? absl::StrCat(kBlockEnd, "\n") : "");
}

TEST(ShapeTableTest, ABlockOfARunThatFailedIsRefused) {
  EXPECT_THAT(
      ExtractBlocks(Block("6.18.68", kVerdictFailed, "A len=1\n")),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("failed")));
}

TEST(ShapeTableTest, TwoBlocksOfOneReleaseMustBeTheSame) {
  std::string same =
      absl::StrCat(Block("6.18.68", kVerdictPassed, "A len=1\n"),
                   Block("6.18.68", kVerdictPassed, "A len=1\n"));
  ASSERT_OK_AND_ASSIGN(ShapeTable table, ExtractBlocks(same));
  EXPECT_EQ(table.at("6.18.68"), ShapeSet{"A len=1"});
  std::string differ =
      absl::StrCat(Block("6.18.68", kVerdictPassed, "A len=1\n"),
                   Block("6.18.68", kVerdictPassed, "A len=1\nB len=2\n"));
  EXPECT_THAT(
      ExtractBlocks(differ),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("differ")));
}

TEST(ShapeTableTest, ABlockWithNoEndIsRefused) {
  EXPECT_THAT(
      ExtractBlocks(Block("6.18.68", kVerdictPassed, "A len=1\n",
                          /*terminated=*/false)),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("no END")));
  // A second BEGIN before the END is the same fault.
  EXPECT_THAT(
      ExtractBlocks(
          absl::StrCat(Block("6.12.122", kVerdictPassed, "A len=1\n", false),
                       Block("6.18.68", kVerdictPassed, "A len=1\n"))),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("no END")));
}

TEST(ShapeTableTest, ATableMayHaveOnlyThePinnedReleases) {
  ASSERT_OK_AND_ASSIGN(
      ShapeTable table,
      ParseShapeTable("kernel 6.12.122\nkernel 6.18.68\nkernel 7.3.9\n"));
  EXPECT_THAT(UnpinnedReleases(table), IsEmpty());
  ASSERT_OK_AND_ASSIGN(ShapeTable fourth,
                       ParseShapeTable("kernel 6.12.122\nkernel 6.18.68\n"
                                       "kernel 6.6.1\nkernel 7.3.9\n"));
  EXPECT_THAT(UnpinnedReleases(fourth), HasSubstr("6.6.1"));
  EXPECT_THAT(MissingReleases(fourth), IsEmpty());
}

TEST(VerdictTest, PassedNeedsEveryTestToHaveRunAndPassed) {
  constexpr int kTests = 13;
  EXPECT_EQ(Verdict(false, kTests, kTests, ""), kVerdictPassed);
  EXPECT_EQ(Verdict(true, kTests, kTests, ""), kVerdictFailed);
  EXPECT_EQ(Verdict(false, kTests, kTests, "a problem"), kVerdictFailed);
  // A filter, a disabled or a skipped test: fewer tests ran than there are.
  EXPECT_EQ(Verdict(false, 1, kTests, ""), kVerdictPartial);
  // A failure is the worse word.
  EXPECT_EQ(Verdict(true, 1, kTests, ""), kVerdictFailed);
}

TEST(ExtractBlocksTest, ABlockOfAPartialRunIsRefused) {
  EXPECT_THAT(
      ExtractBlocks(Block("6.18.68", kVerdictPartial, "A len=1\n")),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("partial")));
}

// What the regenerator makes of logs: the new table, or the refusal.
constexpr std::string_view kOldTable = "# header\nkernel 6.12.122\nOLD len=0\n";

std::string PinnedLog(std::string_view release, std::string_view verdict) {
  return Block(release, verdict, "A len=1\n");
}

TEST(RegeneratedTableTest, IsTheBlocksUnderTheOldHeader) {
  ASSERT_OK_AND_ASSIGN(std::string text,
                       RegeneratedTable({PinnedLog("6.12.122", kVerdictPassed),
                                         PinnedLog("6.18.68", kVerdictPassed),
                                         PinnedLog("7.3.9", kVerdictPassed)},
                                        kOldTable));
  EXPECT_EQ(text,
            "# header\nkernel 6.12.122\nA len=1\nkernel 6.18.68\nA len=1\n"
            "kernel 7.3.9\nA len=1\n");
}

TEST(RegeneratedTableTest, RefusesALogOfARunThatDidNotPass) {
  for (std::string_view verdict : {kVerdictFailed, kVerdictPartial}) {
    EXPECT_THAT(
        RegeneratedTable(
            {PinnedLog("6.12.122", kVerdictPassed),
             PinnedLog("6.18.68", verdict), PinnedLog("7.3.9", kVerdictPassed)},
            kOldTable),
        StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr(verdict)));
  }
}

TEST(RegeneratedTableTest, RefusesAKernelThatIsNotPinned) {
  EXPECT_THAT(
      RegeneratedTable({PinnedLog("6.12.122", kVerdictPassed),
                        PinnedLog("6.18.68", kVerdictPassed),
                        PinnedLog("7.3.9", kVerdictPassed),
                        PinnedLog("6.6.1", kVerdictPassed)},
                       kOldTable),
      StatusIs(absl::StatusCode::kFailedPrecondition, HasSubstr("6.6.1")));
}

TEST(RegeneratedTableTest, RefusesTwoLogsWithDifferentBlocksOfOneKernel) {
  EXPECT_THAT(
      RegeneratedTable({PinnedLog("6.12.122", kVerdictPassed),
                        Block("6.12.122", kVerdictPassed, "A len=2\n"),
                        PinnedLog("6.18.68", kVerdictPassed),
                        PinnedLog("7.3.9", kVerdictPassed)},
                       kOldTable),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("6.12.122")));
}

TEST(RegeneratedTableTest, RefusesAPinnedKernelWithNoBlock) {
  EXPECT_THAT(RegeneratedTable({PinnedLog("6.12.122", kVerdictPassed),
                                PinnedLog("7.3.9", kVerdictPassed)},
                               kOldTable),
              StatusIs(absl::StatusCode::kNotFound, HasSubstr("6.18.68")));
}

TEST(RegeneratedTableTest, RefusesALogWithNoBlockOrATornOne) {
  EXPECT_THAT(RegeneratedTable({"nothing\n"}, kOldTable),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(
      RegeneratedTable({Block("6.12.122", kVerdictPassed, "A len=1\n", false)},
                       kOldTable),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("no END")));
}

TEST(InitReplyProblemTest, TheKeysAreValidOnlyWithFullStructsAndNoExtensions) {
  EXPECT_EQ(InitReplyProblem(kFirstFullStructsMinor, 0), "");
  EXPECT_EQ(InitReplyProblem(FUSE_KERNEL_MINOR_VERSION, FUSE_ASYNC_READ), "");
  EXPECT_THAT(InitReplyProblem(kFirstFullStructsMinor - 1, 0),
              HasSubstr("shape keys are not valid"));
  // No INIT reply recorded: nothing is known, which is a problem.
  EXPECT_THAT(InitReplyProblem(kNoInitReply, 0),
              HasSubstr("shape keys are not valid"));
  for (uint64_t flag :
       {uint64_t{FUSE_SETXATTR_EXT}, uint64_t{FUSE_SECURITY_CTX},
        uint64_t{FUSE_CREATE_SUPP_GROUP}}) {
    EXPECT_THAT(InitReplyProblem(kFirstFullStructsMinor, flag),
                HasSubstr("shape keys are not valid"))
        << flag;
  }
}

TEST(ShapeTableTest, ACompareNamesTheKeysThatDifferAndTheFix) {
  ASSERT_OK_AND_ASSIGN(ShapeTable table, ParseShapeTable(kTableText));
  EXPECT_EQ(CompareToTable("6.18.68", table.at("6.18.68"), table), "");
  std::string diff =
      CompareToTable("6.18.68", {"GETATTR len=16", "OPEN len=8"}, table);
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
  ASSERT_OK_AND_ASSIGN(std::string text,
                       ReadFileToString(absl::StrCat(
                           TestEnvironmentValue("TEST_SRCDIR"),
                           "/_main/test/qemu/guest/", "observed_shapes.txt")));
  ASSERT_OK_AND_ASSIGN(ShapeTable table, ParseShapeTable(text));
  EXPECT_THAT(MissingReleases(table), IsEmpty());
  EXPECT_THAT(UnpinnedReleases(table), IsEmpty());
  for (const auto &[release, keys] : table) {
    EXPECT_FALSE(keys.empty()) << release;
  }
  absl::PrintF("keys the kernels do not all send:\n%s\n",
               KernelDifferences(table));
}

}  // namespace
}  // namespace dcfs
