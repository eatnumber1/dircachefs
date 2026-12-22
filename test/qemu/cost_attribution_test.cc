// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/cost_attribution.h"

#include <linux/btf.h>

#include <climits>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/environment.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

// BTF v1 magic and version, the first u32 of a header (btf.rst 2.1).
constexpr uint32_t kBtfMagicVersion = 0x0001eb9f;
// A type's info word: its kind in bits 24 to 28 (BTF_INFO_KIND) and its
// kind_flag in bit 31 (BTF_INFO_KFLAG), both in linux/btf.h.
constexpr uint32_t kKindShift = 24;
constexpr uint32_t kKindFlagShift = 31;
// A bitfield member's size is in the top byte of its offset word
// (BTF_MEMBER_BITFIELD_SIZE, linux/btf.h).
constexpr uint32_t kBitfieldSizeShift = 24;
// A kind this reader does not know: chosen, one past the last kind of
// linux/btf.h.
constexpr uint32_t kUnknownKind = BTF_KIND_ENUM64 + 1;

// Chosen: the CPU time and disk counters the COST lines print, distinct from
// one another so that each shows in its own field.
constexpr uint64_t kCpuMicros = 7;
constexpr uint64_t kSectorsRead = 3;
constexpr uint64_t kSectorsWritten = 4;
constexpr uint64_t kFlushes = 5;
constexpr uint64_t kVfsReads = 3;
constexpr uint64_t kVfsReadBytes = 12288;
constexpr uint64_t kVfsWriteBytes = 8192;

uint32_t Info(uint32_t kind, uint32_t vlen) {
  return kind << kKindShift | vlen;
}

// BTF v1 u32 words, per docs.kernel.org/bpf/btf.html. Deliberately use
// offsets unlike the guest kernel so a hard-coded layout cannot pass.
void Words(std::string &out, std::initializer_list<uint32_t> values) {
  for (uint32_t value : values) {
    for (unsigned int byte = 0; byte < sizeof(value); ++byte) {
      out.push_back(
          static_cast<char>((value >> (byte * CHAR_BIT)) &
                            std::numeric_limits<unsigned char>::max()));
    }
  }
}

std::string Btf(std::string_view types, std::string_view strings) {
  std::string result;
  Words(result, {kBtfMagicVersion, static_cast<uint32_t>(sizeof(btf_header)), 0,
                 static_cast<uint32_t>(types.size()),
                 static_cast<uint32_t>(types.size()),
                 static_cast<uint32_t>(strings.size())});
  absl::StrAppend(&result, types, strings);
  return result;
}

TEST(CostBtfTest, ResolvesMembersAndSuffixSharedNamesAndEnums) {
  constexpr char kStrings[] = "\0file\0prefix_f_inode\0BIO_CGROUP_ACCT\0";
  // Chosen: the names' offsets into kStrings, the struct's size, the enum's
  // size (sizeof(int), the size of an enum of 32-bit values) and the member
  // and value the test reads.
  constexpr uint32_t kFileName = 1;
  constexpr uint32_t kFInodeName = 13;
  constexpr uint32_t kBioCgroupAcctName = 21;
  constexpr uint32_t kStructSize = 64;
  constexpr uint32_t kEnumSize = sizeof(int);
  constexpr uint32_t kFileInodeOffset = 24;
  constexpr uint32_t kBioCgroupAcctValue = 7;
  std::string types;
  Words(types, {kFileName, Info(BTF_KIND_STRUCT, 1), kStructSize, kFInodeName,
                0, kFileInodeOffset * CHAR_BIT});
  Words(types, {0, Info(BTF_KIND_ENUM, 1), kEnumSize, kBioCgroupAcctName,
                kBioCgroupAcctValue});
  ASSERT_OK_AND_ASSIGN(auto layout,
                       ReadLayout(Btf(types, {kStrings, sizeof(kStrings)})));
  EXPECT_EQ(layout.at("file.f_inode"), kFileInodeOffset);
  EXPECT_EQ(layout.at("enum.BIO_CGROUP_ACCT"), kBioCgroupAcctValue);
}

TEST(CostBtfTest, PromotesAnonymousStructAndUnionMembers) {
  constexpr char kStrings[] = "\0file\0f_path\0";
  // Chosen: the offsets of the anonymous members, in bytes, which add up to
  // the offset of f_path, and the struct and union sizes, which are unread.
  constexpr uint32_t kFileName = 1;
  constexpr uint32_t kFPathName = 6;
  constexpr uint32_t kStructSize = 64;
  constexpr uint32_t kUnionSize = 32;
  constexpr uint32_t kAnonStructOffset = 16;
  constexpr uint32_t kAnonUnionOffset = 8;
  constexpr uint32_t kInnerStructSize = 16;
  constexpr uint32_t kFPathOffset = 0;
  // BTF type ids count from 1 in record order: file, the union, this struct.
  constexpr uint32_t kInnerStructId = 3;
  constexpr uint32_t kFPathInFile = kAnonStructOffset + kAnonUnionOffset;
  std::string types;
  Words(types, {kFileName, Info(BTF_KIND_STRUCT, 1), kStructSize, 0, 2,
                kAnonStructOffset * CHAR_BIT});
  Words(types, {0, Info(BTF_KIND_UNION, 1), kUnionSize, 0, kInnerStructId,
                kAnonUnionOffset * CHAR_BIT});
  Words(types, {0, Info(BTF_KIND_STRUCT, 1), kInnerStructSize, kFPathName, 0,
                kFPathOffset});
  ASSERT_OK_AND_ASSIGN(auto layout,
                       ReadLayout(Btf(types, {kStrings, sizeof(kStrings)})));
  EXPECT_EQ(layout.at("file.f_path"), kFPathInFile);
}

TEST(CostBtfTest, ReadsTheSizeOfStructPage) {
  constexpr char kStrings[] = "\0page\0compound_info\0";
  // Chosen: the names' offsets, a size that is not the kernel's 64, and the
  // offset of the member.
  constexpr uint32_t kPageName = 1;
  constexpr uint32_t kInfoName = 6;
  constexpr uint32_t kStructSize = 72;
  constexpr uint32_t kInfoOffset = 8;
  std::string types;
  Words(types, {kPageName, Info(BTF_KIND_STRUCT, 1), kStructSize, kInfoName, 0,
                kInfoOffset * CHAR_BIT});
  ASSERT_OK_AND_ASSIGN(auto layout,
                       ReadLayout(Btf(types, {kStrings, sizeof(kStrings)})));
  EXPECT_EQ(layout.at("sizeof.page"), kStructSize);
  EXPECT_EQ(layout.at("page.compound_info"), kInfoOffset);
}

// Chosen: where the head word is, and two sizes of struct page, one a power
// of two (Linux 7.x's 64 bytes) and one not.
constexpr uint32_t kHeadWordOffset = 8;
constexpr uint32_t kPowerOfTwoPage = 64;
constexpr uint32_t kOtherPage = 72;

TEST(PageHeadTest, A6xKernelUsesThePointerForm) {
  // compound_head holds the head's address plus one; whether HVO is built
  // in does not matter to it (page-flags.h of Linux 6.18, _compound_head).
  for (bool hvo : {false, true}) {
    ASSERT_OK_AND_ASSIGN(
        auto head, ChoosePageHead({{"page.compound_head", kHeadWordOffset},
                                   {"sizeof.page", kPowerOfTwoPage}},
                                  hvo));
    EXPECT_EQ(head.offset, kHeadWordOffset);
    EXPECT_FALSE(head.mask);
  }
}

TEST(PageHeadTest, A7xKernelWithHvoAndAPowerOfTwoPageUsesTheMask) {
  ASSERT_OK_AND_ASSIGN(auto head,
                       ChoosePageHead({{"page.compound_info", kHeadWordOffset},
                                       {"sizeof.page", kPowerOfTwoPage}},
                                      true));
  EXPECT_EQ(head.offset, kHeadWordOffset);
  EXPECT_TRUE(head.mask);
}

TEST(PageHeadTest, RefusesCompoundInfoWithoutTheMask) {
  // Linux 7.3.9's compound_info_has_mask() is false here, and the pointer
  // form it then has is a kernel nobody runs this on.
  EXPECT_THAT(ChoosePageHead({{"page.compound_info", kHeadWordOffset},
                              {"sizeof.page", kPowerOfTwoPage}},
                             false),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("CONFIG_HUGETLB_PAGE_OPTIMIZE_VMEMMAP")));
  EXPECT_THAT(
      ChoosePageHead({{"page.compound_info", kHeadWordOffset},
                      {"sizeof.page", kOtherPage}},
                     true),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("power of two")));
}

TEST(PageHeadTest, RefusesCompoundInfoWithoutTheSizeOfPage) {
  EXPECT_THAT(
      ChoosePageHead({{"page.compound_info", kHeadWordOffset}}, true),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("sizeof.page")));
}

TEST(PageHeadTest, NamesBothFieldsWhenNeitherIsThere) {
  EXPECT_THAT(ChoosePageHead({{"sizeof.page", kPowerOfTwoPage}}, true),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       AllOf(HasSubstr("page.compound_head"),
                             HasSubstr("page.compound_info"))));
}

TEST(CostBtfTest, RejectsAnonymousAggregateCycles) {
  constexpr char kStrings[] = "\0file\0";
  constexpr uint32_t kFileName = 1;
  constexpr uint32_t kStructSize = 64;
  std::string types;
  Words(types, {kFileName, Info(BTF_KIND_STRUCT, 1), kStructSize, 0, 1, 0});
  EXPECT_THAT(
      ReadLayout(Btf(types, {kStrings, sizeof(kStrings)})),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("cyclic")));
}

TEST(CostBtfTest, SkipsEveryOtherV1Kind) {
  // Chosen: the file's struct size and the offset of its f_inode member.
  constexpr uint32_t kFileName = 1;
  constexpr uint32_t kFInodeName = 6;
  constexpr uint32_t kStructSize = 64;
  constexpr uint32_t kFileInodeOffset = 16;
  std::string types;
  for (uint32_t kind = BTF_KIND_INT; kind <= BTF_KIND_ENUM64; ++kind) {
    if (kind == BTF_KIND_STRUCT || kind == BTF_KIND_ENUM) continue;
    uint32_t count = static_cast<uint32_t>(
        kind == BTF_KIND_UNION || kind == BTF_KIND_FUNC_PROTO ||
        kind == BTF_KIND_DATASEC || kind == BTF_KIND_ENUM64);
    Words(types, {0, Info(kind, count), 0});
    if (kind == BTF_KIND_INT || kind == BTF_KIND_VAR ||
        kind == BTF_KIND_DECL_TAG) {
      Words(types, {0});
    }
    if (kind == BTF_KIND_ARRAY || kind == BTF_KIND_UNION ||
        kind == BTF_KIND_DATASEC || kind == BTF_KIND_ENUM64) {
      Words(types, {0, 0, 0});
    }
    if (kind == BTF_KIND_FUNC_PROTO) Words(types, {0, 0});
  }
  constexpr char kStrings[] = "\0file\0f_inode\0";
  Words(types, {kFileName, Info(BTF_KIND_STRUCT, 1), kStructSize, kFInodeName,
                0, kFileInodeOffset * CHAR_BIT});
  ASSERT_OK_AND_ASSIGN(auto layout,
                       ReadLayout(Btf(types, {kStrings, sizeof(kStrings)})));
  EXPECT_EQ(layout.at("file.f_inode"), kFileInodeOffset);
}

TEST(CostBtfTest, RejectsMalformedInputs) {
  // Chosen: the sizes of the inputs below, one byte short of a header.
  constexpr size_t kHeaderOnly = sizeof(btf_header);
  constexpr uint32_t kOneNameByte = 1;
  constexpr uint32_t kBadNameOffset = 9;
  EXPECT_THAT(ReadLayout(""), StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ReadLayout(std::string(kHeaderOnly, '\0')),
              StatusIs(absl::StatusCode::kInvalidArgument));
  std::string types;
  Words(types, {0, Info(kUnknownKind, 0), 0});
  EXPECT_THAT(ReadLayout(Btf(types, std::string(kOneNameByte, '\0'))),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("kind")));
  types.clear();
  Words(types, {0, Info(BTF_KIND_STRUCT, 1), 0});
  EXPECT_THAT(
      ReadLayout(Btf(types, std::string(kOneNameByte, '\0'))),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("record")));
  EXPECT_THAT(ReadLayout(Btf("x", std::string(kOneNameByte, '\0'))),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("type")));
  types.clear();
  Words(types, {kBadNameOffset, Info(BTF_KIND_PTR, 0), 0});
  EXPECT_THAT(
      ReadLayout(Btf(types, std::string(kOneNameByte, '\0'))),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("offset")));
  types.clear();
  Words(types, {0, Info(BTF_KIND_PTR, 0), 0});
  EXPECT_THAT(ReadLayout(Btf(types, "unterminated")),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("name")));
  std::string truncated = Btf(types, std::string(kOneNameByte, '\0'));
  truncated.pop_back();
  EXPECT_THAT(
      ReadLayout(truncated),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("section")));
}

TEST(CostBtfTest, DoesNotUseBitfieldsOrUnalignedMembersAsOffsets) {
  constexpr char kStrings[] = "\0file\0f_inode\0";
  // Chosen: a bit offset that is not byte-aligned, and a bitfield of eight
  // bits at bit 16.
  constexpr uint32_t kUnalignedBits = 1;
  constexpr uint32_t kBitfieldBits = 8;
  constexpr uint32_t kBitfieldOffset = 16;
  constexpr uint32_t kFileName = 1;
  constexpr uint32_t kFInodeName = 6;
  constexpr uint32_t kStructSize = 64;
  constexpr uint32_t kBitfieldMember =
      kBitfieldBits << kBitfieldSizeShift | kBitfieldOffset;
  for (uint32_t bits : {kUnalignedBits, kBitfieldMember}) {
    std::string types;
    Words(types, {kFileName, 1U << kKindFlagShift | Info(BTF_KIND_STRUCT, 1),
                  kStructSize, kFInodeName, 0, bits});
    ASSERT_OK_AND_ASSIGN(auto layout,
                         ReadLayout(Btf(types, {kStrings, sizeof(kStrings)})));
    EXPECT_FALSE(layout.contains("file.f_inode"));
  }
}

TEST(CostCollectionTest, FailsClosedOnKernelAggregationErrorsAndMissedProbes) {
  EXPECT_THAT(CheckAggregationErrors(0), IsOk());
  EXPECT_THAT(CheckAggregationErrors(1), StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(
      CheckProbeProfile(
          "file_open 42 0\nbio_queue 100 0\nvfs_read_entry 1 0\n"
          "vfs_write_entry 2 0\nvfs_readv_entry 3 0\nvfs_writev_entry 4 0\n"
          "vfs_read_return 5 0\nvfs_write_return 6 0\n"
          "vfs_readv_return 7 0\nvfs_writev_return 8 0\n"),
      IsOk());
  for (std::string_view profile :
       {"", "file_open 42", "file_open 42 invalid"}) {
    EXPECT_THAT(CheckProbeProfile(profile),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
  for (std::string_view probe :
       {"file_open", "bio_queue", "vfs_read_entry", "vfs_write_entry",
        "vfs_readv_entry", "vfs_writev_entry", "vfs_read_return",
        "vfs_write_return", "vfs_readv_return", "vfs_writev_return"}) {
    EXPECT_THAT(CheckProbeProfile(absl::StrCat(probe, " 42 1\n")),
                StatusIs(absl::StatusCode::kDataLoss));
  }
}

TEST(CostCollectionTest, RequiresEqualityWithIoStatBeforeAnySubtraction) {
  // Chosen: byte counts for the reconciliation, one page and two pages.
  constexpr uint64_t kPage = 4096;
  constexpr uint64_t kTwoPages = 8192;
  EXPECT_THAT(ReconcileWrites({.raw_bytes = kTwoPages, .excluded_bytes = kPage},
                              kTwoPages),
              IsOk());
  EXPECT_THAT(ReconcileWrites({.raw_bytes = kPage}, kTwoPages),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(ReconcileWrites({.raw_bytes = kTwoPages}, kPage),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(
      ReconcileWrites({.raw_bytes = kPage, .excluded_bytes = kTwoPages}, kPage),
      StatusIs(absl::StatusCode::kDataLoss));
}

TEST(CostCollectionTest, ReadsOnlyCompleteNumericLedgerHeaders) {
  // Chosen: byte counts of the ledger's headers, one and two pages.
  constexpr uint64_t kPage = 4096;
  constexpr uint64_t kTwoPages = 8192;
  ASSERT_OK_AND_ASSIGN(
      auto result,
      ReadCostLedger("raw_bytes=8192\nexcluded_bytes=4096\nledger\n"));
  EXPECT_EQ(result.raw_bytes, kTwoPages);
  EXPECT_EQ(result.excluded_bytes, kPage);
  for (std::string_view invalid :
       {"", "raw_bytes=8192", "raw_bytes=bad\nexcluded_bytes=0",
        "raw_bytes=1\nexcluded_bytes=bad", "raw_bytes=1\nwrong=0"}) {
    EXPECT_THAT(ReadCostLedger(invalid),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
}

TEST(CostCollectionTest, ReadsOnlyCompleteVfsMeterHeaders) {
  // Chosen: the meter's counts in the header below.
  constexpr uint64_t kReads = 10;
  constexpr uint64_t kReadBytes = 40960;
  constexpr uint64_t kWrites = 2;
  constexpr uint64_t kWriteBytes = 8192;
  ASSERT_OK_AND_ASSIGN(
      auto result,
      ReadVfsCounts("vfs_reads=10 vfs_read_bytes=40960 vfs_writes=2 "
                    "vfs_write_bytes=8192\nCOST-FILE-VFS-READ file=x\n"));
  EXPECT_EQ(result.reads, kReads);
  EXPECT_EQ(result.read_bytes, kReadBytes);
  EXPECT_EQ(result.writes, kWrites);
  EXPECT_EQ(result.write_bytes, kWriteBytes);
  for (std::string_view invalid :
       {"", "vfs_reads=10",
        "vfs_reads=bad vfs_read_bytes=0 vfs_writes=0 vfs_write_bytes=0",
        "vfs_read_bytes=0 vfs_reads=0 vfs_writes=0 vfs_write_bytes=0",
        "vfs_reads=10 vfs_read_bytes=0 vfs_writes=0"}) {
    EXPECT_THAT(ReadVfsCounts(invalid),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
}

TEST(CostCollectionTest, AttributesReadBioToKnownFile) {
  // Chosen: the two reads' byte counts, one page and two pages' worth.
  constexpr uint64_t kPage = 4096;
  constexpr uint64_t kTwoPages = 8192;
  constexpr uint64_t kTotalRead = kTwoPages + kPage;
  Attribution result;
  AddReadBio(result, "database", kTwoPages, 1);
  AddReadBio(result, "database", kPage, 1);
  EXPECT_EQ(result.reads.at("database").bytes, kTotalRead);
  EXPECT_EQ(result.reads.at("database").count, 2);
  EXPECT_EQ(result.raw_bytes, 0);
  EXPECT_EQ(result.excluded_bytes, 0);
}

TEST(CostCollectionTest, KeepsUnknownReadBioUnattributed) {
  constexpr uint64_t kPage = 4096;
  Attribution result;
  AddReadBio(result, "", kPage, 1);
  EXPECT_EQ(result.reads.at("unattributed").bytes, kPage);
  EXPECT_EQ(result.reads.at("unattributed").count, 1);
}

// A report only reads io.stat sums: formatting must not insert the counters a
// cgroup lacks (an insertion rehashes the map and frees the slots of the
// references already passed on, a heap-use-after-free under ASan), and a
// counter the cgroup lacks reads 0. An absent meter (attribution off) prints ?
// for its four keys, not 0, so a missing meter does not read as a measured
// "no I/O"; a present meter prints its counts.
TEST(CostReportTest, FormatCostLineReadsWithoutInserting) {
  absl::flat_hash_map<std::string, uint64_t> io;
  DiskCounts disks = {1, 2, kSectorsRead, kSectorsWritten, kFlushes};
  EXPECT_EQ(FormatCostLine(kCpuMicros, disks, io, 0, std::nullopt),
            "COST cpu_us=7 reads=1 writes=2 sectors_read=3 sectors_written=4 "
            "flushes=5 dcfs_reads=0 dcfs_writes=0 dcfs_read_bytes=0 "
            "dcfs_write_bytes=0 dcfs_vfs_reads=? dcfs_vfs_read_bytes=? "
            "dcfs_vfs_writes=? dcfs_vfs_write_bytes=?");
  EXPECT_THAT(io, IsEmpty());
  // Chosen: the meter's counts, which the line prints back.
  VfsCounts vfs{.reads = kVfsReads,
                .read_bytes = kVfsReadBytes,
                .writes = 2,
                .write_bytes = kVfsWriteBytes};
  EXPECT_EQ(FormatCostLine(kCpuMicros, disks, io, 0, vfs),
            "COST cpu_us=7 reads=1 writes=2 sectors_read=3 sectors_written=4 "
            "flushes=5 dcfs_reads=0 dcfs_writes=0 dcfs_read_bytes=0 "
            "dcfs_write_bytes=0 dcfs_vfs_reads=3 dcfs_vfs_read_bytes=12288 "
            "dcfs_vfs_writes=2 dcfs_vfs_write_bytes=8192");
  EXPECT_THAT(io, IsEmpty());
}

// A shard's COST line says which shard it is of (gtest's own variables, which
// run-qemu.sh gives the guest), counted from 1 as the verdict is, so that the
// lines of one target's shards are not summed as one run's.
TEST(CostReportTest, ShardWordNamesTheShardOrIsEmpty) {
  EXPECT_EQ(CostShardWord("5", "0"), " shard=1/5");
  EXPECT_EQ(CostShardWord("5", "4"), " shard=5/5");
  EXPECT_EQ(CostShardWord("", ""), "");
  EXPECT_EQ(CostShardWord("0", "0"), "");
  EXPECT_EQ(CostShardWord("5", "5"), "");
  EXPECT_EQ(CostShardWord("x", "0"), "");
}

// The word of the GTEST variables of an Environment given; the form without
// one, which cost_report calls, reads the process's own start environment
// (environment_probe_test).
TEST(CostReportTest, ShardWordFromEnvironmentReadsGtestsVariables) {
  // Chosen: the shard count and the index (zero-based) the environment names.
  constexpr std::string_view kShards = "5";
  constexpr std::string_view kIndex = "2";
  EXPECT_EQ(CostShardWordFromEnvironment(
                Environment({{"GTEST_TOTAL_SHARDS", std::string(kShards)},
                             {"GTEST_SHARD_INDEX", std::string(kIndex)}})),
            " shard=3/5");
  EXPECT_EQ(CostShardWordFromEnvironment(Environment()), "");
}

// The disk of a User-Mode Linux guest is ubd<letter>, not vd<letter>: its
// counters are counted like the others.
TEST(CostReportTest, CountsTheDisksOfEveryGuestKernel) {
  for (std::string_view name : {"vdb", "sda", "loop0", "ubdb"}) {
    EXPECT_TRUE(IsTestDisk(name)) << name;
  }
  for (std::string_view name : {"ram0", "nbd0", "dm-0", "sr0"}) {
    EXPECT_FALSE(IsTestDisk(name)) << name;
  }
}

// A test that names a disk and has no block device of it reads no counter: the
// disk fields print ?, never a measured-looking 0. The UML kernel builds the
// loop driver in, so /sys/block always lists loop0 to loop7, and a guest that
// found no ubdb must not be taken for one that did. A test with no disk has
// nothing to count, and 0 is right.
TEST(CostReportTest, UnknownDiskCountersPrintAQuestionMark) {
  std::vector<std::string> only_loops = {"loop0", "loop1", "loop2", "loop3",
                                         "loop4", "loop5", "loop6", "loop7"};
  EXPECT_FALSE(DiskCountersKnown("vdb:ext4", only_loops, {}));
  EXPECT_FALSE(DiskCountersKnown("vdb:ext4", {}, {}));
  EXPECT_FALSE(DiskCountersKnown("vdb:ext4", {"loop0", "ubda", "vdc"}, {}));
  EXPECT_TRUE(DiskCountersKnown("vdb:ext4", {"loop0", "vda", "vdb"}, {}));
  EXPECT_TRUE(DiskCountersKnown("vdb:ext4", {"loop0", "loop1", "ubdb"}, {}));
  EXPECT_TRUE(DiskCountersKnown("sda:ext4", {"sda"}, {{"sda", 0}}));
  EXPECT_FALSE(DiskCountersKnown("sda:ext4", {"loop0", "vda"}, {}));
  // A declared sda whose disk is counted but has no LUN entry (its link did
  // not resolve) is unknown, not taken for the kernel's own sda.
  EXPECT_FALSE(DiskCountersKnown("sda:ext4", {"sda"}, {}));
  EXPECT_TRUE(DiskCountersKnown("", {}, {}));
  EXPECT_TRUE(DiskCountersKnown("", only_loops, {}));
  // The declared letter of a SCSI disk is its LUN, the kernel names the disk
  // in probe order: the one disk of a test that declares sdb is sda, whose
  // LUN is 1. A link that did not resolve names no LUN.
  EXPECT_TRUE(DiskCountersKnown("sdb:ext4", {"sda"}, {{"sda", 1}}));
  EXPECT_FALSE(DiskCountersKnown("sdb:ext4", {"sda"}, {{"sda", 0}}));
  EXPECT_FALSE(DiskCountersKnown("sdb:ext4", {"sda"}, {}));
  EXPECT_TRUE(
      DiskCountersKnown("sda:ext4", {"sda", "sdb"}, {{"sda", 1}, {"sdb", 0}}));
  EXPECT_THAT(ScsiLunOf("../../../0:0:0:2"), testing::Optional(2));
  EXPECT_THAT(ScsiLunOf("../../../0:0:0:x"), testing::Eq(std::nullopt));
  EXPECT_THAT(ScsiLunOf("device"), testing::Eq(std::nullopt));
  absl::flat_hash_map<std::string, uint64_t> io;
  EXPECT_EQ(FormatCostLine(kCpuMicros, std::nullopt, io, 0, std::nullopt),
            "COST cpu_us=7 reads=? writes=? sectors_read=? sectors_written=? "
            "flushes=? dcfs_reads=? dcfs_writes=? dcfs_read_bytes=? "
            "dcfs_write_bytes=? dcfs_vfs_reads=? dcfs_vfs_read_bytes=? "
            "dcfs_vfs_writes=? dcfs_vfs_write_bytes=?");
}

// The daemon's own counts, summed over the counters files of every daemon the
// guest started (dcfs/testonly/cost_counter.h writes one file per daemon), by
// the COST key a budget names. FORGET and BATCH_FORGET are left out: the kernel
// chooses how it groups them (6 or 8 of them in identical runs).
TEST(DaemonCountsTest, SumsTheCountersOfEveryDaemonAndLeavesTheForgetsOut) {
  ASSERT_OK_AND_ASSIGN(
      auto counts,
      SumDaemonCounters(
          {"steps 10\ntransactions 3\ndurable_transactions 2\n"
           "backing_calls 7\ncache_durable_points 2\nrequest.LOOKUP 4\n"
           "request.FORGET 6\nrequest.BATCH_FORGET 1\n",
           "steps 5\ntransactions 1\ndurable_transactions 1\n"
           "backing_calls 1\ncache_durable_points 1\nrequest.LOOKUP 2\n"
           "request.READDIRPLUS 9\nrequest.FORGET 8\n"}));
  // Chosen: the sums of the two files' counters, as the files above give them.
  constexpr uint64_t kSteps = 15;
  constexpr uint64_t kTransactions = 4;
  constexpr uint64_t kDurableTransactions = 3;
  constexpr uint64_t kCachePoints = 3;
  constexpr uint64_t kBackingCalls = 8;
  constexpr uint64_t kLookups = 6;
  constexpr uint64_t kReaddirPlus = 9;
  EXPECT_THAT(
      counts,
      testing::UnorderedElementsAre(
          testing::Pair("daemon_steps", kSteps),
          testing::Pair("daemon_transactions", kTransactions),
          testing::Pair("daemon_durable_transactions", kDurableTransactions),
          testing::Pair("daemon_cache_durable_points", kCachePoints),
          testing::Pair("daemon_backing_calls", kBackingCalls),
          testing::Pair("daemon_requests_LOOKUP", kLookups),
          testing::Pair("daemon_requests_READDIRPLUS", kReaddirPlus)));
}

TEST(DaemonCountsTest, ARequestCountOfAnyOtherKernelGroupingIsLeftOut) {
  ASSERT_OK_AND_ASSIGN(auto counts,
                       SumDaemonCounters({"steps 1\nrequest.FORGET 3\n"}));
  EXPECT_THAT(counts, testing::ElementsAre(testing::Pair("daemon_steps", 1)));
  ASSERT_OK_AND_ASSIGN(auto none, SumDaemonCounters({}));
  EXPECT_THAT(none, IsEmpty());
}

// The lines guests wait on (ended.<OP>, lookup_nodes, root_lookups) say when
// the daemon is quiet, not what it cost: COST-DAEMON keeps its keys.
TEST(DaemonCountsTest, TheLinesGuestsWaitOnAreNotACost) {
  // Chosen: the OPEN requests the file counts.
  constexpr uint64_t kOpens = 3;
  ASSERT_OK_AND_ASSIGN(auto counts,
                       SumDaemonCounters({absl::StrCat(
                           "steps 2\nrequest.OPEN 3\nended.OPEN 3\n",
                           "ended.RELEASE 0\nok.OPEN 3\nlookup_nodes 5\n",
                           "root_lookups 1\n")}));
  EXPECT_THAT(counts, testing::UnorderedElementsAre(
                          testing::Pair("daemon_steps", 2),
                          testing::Pair("daemon_requests_OPEN", kOpens)));
  for (std::string_view invalid :
       {"ended. 3\n", "lookup_nodes\n", "root_lookups\n", "ok. 3\n"}) {
    EXPECT_THAT(SumDaemonCounters({std::string(invalid)}),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << invalid;
  }
}

TEST(DaemonCountsTest, ACountersFileThatIsNotACountersFileFails) {
  for (std::string_view invalid :
       {"steps\n", "steps x\n", "unknown 3\n", "request. 3\n", "steps 1 2\n"}) {
    EXPECT_THAT(SumDaemonCounters({std::string(invalid)}),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << invalid;
  }
}

// The VFS meter's per-file rows (guest/cost_lib.sh and cost_attribution_main's
// /tmp/cost-file-vfs), by the file's name: the daemon's read and write calls
// and bytes. Files of a file system with no block device (major 0: /proc, which
// the daemon reads and whose byte counts vary by a byte or two, /sys, and the
// guest's RAM: the counters file) are not the daemon's I/O of the test's disks
// and are left out.
TEST(DaemonCountsTest, SumsTheVfsRowsOfAFileByNameAndLeavesProcOut) {
  // Chosen: the dcfs.db reads' calls and bytes, the two rows the file has.
  constexpr uint64_t kReadCalls = 3;
  constexpr uint64_t kReadBytes = 12288;
  constexpr uint64_t kWalWriteBytes = 4120;
  ASSERT_OK_AND_ASSIGN(
      auto counts,
      SumVfsFiles(
          "vfs_reads=10 vfs_read_bytes=40960 vfs_writes=2 "
          "vfs_write_bytes=8192\n"
          "COST-FILE-VFS-READ file=254:16/12/0/dcfs.db bytes=8192 count=2\n"
          "COST-FILE-VFS-READ file=254:16/13/0/dcfs.db bytes=4096 count=1\n"
          "COST-FILE-VFS-WRITE file=254:16/12/0/dcfs.db-wal bytes=4120 "
          "count=1\n"
          "COST-FILE-VFS-READ file=0:23/4026531/0/status bytes=300 count=3\n"
          "COST-FILE-VFS-WRITE file=0:2/9/0/counters.0 bytes=70 count=2\n"));
  EXPECT_THAT(
      counts,
      testing::UnorderedElementsAre(
          testing::Pair("daemon_vfs_read_calls.dcfs.db", kReadCalls),
          testing::Pair("daemon_vfs_read_bytes.dcfs.db", kReadBytes),
          testing::Pair("daemon_vfs_write_calls.dcfs.db-wal", 1),
          testing::Pair("daemon_vfs_write_bytes.dcfs.db-wal", kWalWriteBytes)));
}

TEST(DaemonCountsTest, ANameThatWouldBreakAKeyIsEscaped) {
  ASSERT_OK_AND_ASSIGN(
      auto counts,
      SumVfsFiles("vfs_reads=1 vfs_read_bytes=1 vfs_writes=0 "
                  "vfs_write_bytes=0\n"
                  "COST-FILE-VFS-READ file=254:16/12/0/a=b\\x20c bytes=1 "
                  "count=1\n"
                  "COST-FILE-VFS-READ file=254:16/13/0/<unknown> bytes=2 "
                  "count=1\n"));
  EXPECT_THAT(counts, testing::UnorderedElementsAre(
                          testing::Pair("daemon_vfs_read_calls.a_b_x20c", 1),
                          testing::Pair("daemon_vfs_read_bytes.a_b_x20c", 1),
                          testing::Pair("daemon_vfs_read_calls._unknown_", 1),
                          testing::Pair("daemon_vfs_read_bytes._unknown_", 2)));
}

TEST(DaemonCountsTest, AMalformedVfsRowFails) {
  for (std::string_view invalid :
       {"vfs_reads=1 vfs_read_bytes=1 vfs_writes=0 vfs_write_bytes=0\n"
        "COST-FILE-VFS-READ file=254:16/12/dcfs.db bytes=1 count=1\n",
        "vfs_reads=1 vfs_read_bytes=1 vfs_writes=0 vfs_write_bytes=0\n"
        "COST-FILE-VFS-READ file=254:16/12/0/x bytes=z count=1\n",
        "vfs_reads=1 vfs_read_bytes=1 vfs_writes=0 vfs_write_bytes=0\n"
        "COST-FILE-VFS-READ file=254:16/12/0/x bytes=1\n"}) {
    EXPECT_THAT(SumVfsFiles(std::string(invalid)),
                StatusIs(absl::StatusCode::kInvalidArgument))
        << invalid;
  }
}

// The report of the counters files never fails: a file that cannot be read as
// counters (a reader that caught the writer in the middle of a rewrite saw a
// line cut short) is one more line of the report, and the files that can be
// read are summed. A request that never came is no count.
TEST(DaemonCountsTest, AFileThatCannotBeReadIsReportedAndTheRestAreSummed) {
  EXPECT_EQ(DaemonCountsReport({{"daemon.1",
                                 "steps 10\n"
                                 "request.LOOKUP 4\n"
                                 "request.READDIR 0\n"},
                                {"daemon.2", "steps 5\nrequest.READDIR "},
                                {"daemon.3", "steps 1\n"}},
                               " shard=1/2"),
            "COST-DAEMON-FILES n=3\n"
            "COST-DAEMON daemon_requests_LOOKUP=4 daemon_steps=11 shard=1/2\n"
            "COST-DAEMON-UNREADABLE file=daemon.2");
}

// A target that asks for the counters (`dcfs_counters=required`, BUILD) fails
// when there are none; any other guest has no such line.
TEST(DaemonCountsTest, RequiredCountersThatAreNotThereFailTheGuest) {
  EXPECT_EQ(MissingCountersVerdict("console=ttyS0 dcfs_counters=required", 0),
            "TEST dcfs-cost-counters FAIL (no daemon wrote a counters file)");
  EXPECT_EQ(MissingCountersVerdict("dcfs_counters=required", 2), "");
  EXPECT_EQ(MissingCountersVerdict("console=ttyS0", 0), "");
  EXPECT_EQ(MissingCountersVerdict("dcfs_counters=requiredx", 0), "");
}

TEST(DaemonCountsTest, NoFilesIsNoReportAndOnlyUnreadableFilesStillSayWhat) {
  EXPECT_EQ(DaemonCountsReport({}, ""), "");
  EXPECT_EQ(DaemonCountsReport({{"daemon.9", "steps"}}, ""),
            "COST-DAEMON-FILES n=1\n"
            "COST-DAEMON\n"
            "COST-DAEMON-UNREADABLE file=daemon.9");
}

// A daemon writes each new text to "<name>.tmp" and renames it over <name>;
// one killed in between leaves the temporary, whole or cut short, which would
// be counted twice or fail to parse. Here it is a directory, which cannot be
// read as a file at all: the report must not even try.
TEST(DaemonCountsTest, ADaemonsTemporaryFileIsNotRead) {
  ASSERT_OK_AND_ASSIGN(
      std::string directory,
      syscalls::mkdtemp(absl::StrCat(
          absl::StripSuffix(::testing::TempDir(), "/"), "/counters.XXXXXX")));
  std::string text = "steps 3\n";
  ASSERT_THAT(WriteStringToFile(directory + "/daemon.1.1", text), IsOk());
  ASSERT_THAT(MakeDirectory(directory + "/daemon.1.1.tmp"), IsOk());
  EXPECT_THAT(
      ReadDaemonCountersFiles(directory),
      IsOkAndHolds(testing::ElementsAre(testing::Pair("daemon.1.1", text))));
  EXPECT_THAT(ReadDaemonCountersFiles(directory + "/none"),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST(DaemonCountsTest, FormatsTheCountsInKeyOrderOnOneLine) {
  // Chosen: the counts the line prints, in key order.
  constexpr uint64_t kSteps = 15;
  constexpr uint64_t kBackingCalls = 8;
  EXPECT_EQ(FormatDaemonCounts({{"daemon_steps", kSteps},
                                {"daemon_backing_calls", kBackingCalls}}),
            "COST-DAEMON daemon_backing_calls=8 daemon_steps=15");
}

}  // namespace
}  // namespace dcfs
