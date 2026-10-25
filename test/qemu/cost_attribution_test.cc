// SPDX-License-Identifier: MIT
#include "test/qemu/cost_attribution.h"

#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>

#include "absl/status/status_matchers.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs::cost {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

// BTF v1 u32 words, per docs.kernel.org/bpf/btf.html. Fixtures deliberately
// use offsets unlike the guest kernel so a hard-coded layout cannot pass.
void Words(std::string &out, std::initializer_list<uint32_t> values) {
  for (uint32_t value : values) {
    for (unsigned int byte = 0; byte < sizeof(value); ++byte) {
      out.push_back(static_cast<char>((value >> (byte * 8)) & 255));
    }
  }
}

std::string Btf(std::string_view types, std::string_view strings) {
  std::string result;
  Words(result, {0x0001eb9f, 24, 0, static_cast<uint32_t>(types.size()),
                 static_cast<uint32_t>(types.size()),
                 static_cast<uint32_t>(strings.size())});
  absl::StrAppend(&result, types, strings);
  return result;
}

TEST(CostBtfTest, ResolvesMembersAndSuffixSharedNamesAndEnums) {
  // The member references the suffix "f_inode" inside "prefix_f_inode".
  constexpr char kStrings[] = "\0file\0prefix_f_inode\0BIO_CGROUP_ACCT\0";
  std::string types;
  Words(types, {1, 4U << 24 | 1, 64, 13, 0, 24 * 8});
  Words(types, {0, 6U << 24 | 1, 4, 21, 7});
  ASSERT_OK_AND_ASSIGN(auto layout,
                       ReadLayout(Btf(types, {kStrings, sizeof(kStrings)})));
  EXPECT_EQ(layout.at("file.f_inode"), 24);
  EXPECT_EQ(layout.at("enum.BIO_CGROUP_ACCT"), 7);
}

TEST(CostCollectionTest, FailsClosedOnLostEventsOrMissingLossCounters) {
  constexpr std::string_view kClean =
      "entries: 123\noverrun: 0\ncommit overrun: 0\ndropped events: 0\n";
  EXPECT_THAT(CheckTraceStats(kClean), IsOk());
  EXPECT_THAT(CheckTraceStats("overrun: 0"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(CheckTraceStats("overrun: invalid"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  for (std::string_view field :
       {"overrun", "commit overrun", "dropped events"}) {
    EXPECT_THAT(CheckTraceStats(absl::StrCat(field, ": 1\n", kClean)),
                StatusIs(absl::StatusCode::kDataLoss));
  }
}

TEST(CostCollectionTest, FailsClosedOnMissedOrMissingProbes) {
  EXPECT_THAT(CheckProbeProfile("file_open 42 0\nbio_queue 100 0\n"), IsOk());
  EXPECT_THAT(CheckProbeProfile(""),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(CheckProbeProfile("file_open 42"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(CheckProbeProfile("file_open 42 invalid"),
              StatusIs(absl::StatusCode::kInvalidArgument));
  for (std::string_view probe : {"file_open", "bio_queue"}) {
    EXPECT_THAT(CheckProbeProfile(absl::StrCat(probe, " 42 1\n")),
                StatusIs(absl::StatusCode::kDataLoss));
  }
}

TEST(CostCollectionTest, RequiresEqualityWithIoStatBeforeAnySubtraction) {
  EXPECT_THAT(
      ReconcileWrites({.raw_bytes = 8192, .excluded_bytes = 4096}, 8192),
      IsOk());
  EXPECT_THAT(ReconcileWrites({.raw_bytes = 4096}, 8192),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(ReconcileWrites({.raw_bytes = 8192}, 4096),
              StatusIs(absl::StatusCode::kDataLoss));
  EXPECT_THAT(
      ReconcileWrites({.raw_bytes = 4096, .excluded_bytes = 8192}, 4096),
      StatusIs(absl::StatusCode::kDataLoss));
}

TEST(CostBtfTest, SkipsEveryOtherV1Kind) {
  std::string types;
  // Every kind's trailing words, with vlen=1 where the record uses vlen.
  for (uint32_t kind = 1; kind <= 19; ++kind) {
    if (kind == 4 || kind == 6) continue;
    uint32_t count = (kind == 5 || kind == 13 || kind == 15 || kind == 19);
    Words(types, {0, kind << 24 | count, 0});
    if (kind == 1 || kind == 14 || kind == 17) Words(types, {0});
    if (kind == 3 || kind == 5 || kind == 15 || kind == 19)
      Words(types, {0, 0, 0});
    if (kind == 13) Words(types, {0, 0});
  }
  constexpr char kStrings[] = "\0file\0f_inode\0";
  Words(types, {1, 4U << 24 | 1, 64, 6, 0, 16 * 8});
  ASSERT_OK_AND_ASSIGN(auto layout,
                       ReadLayout(Btf(types, {kStrings, sizeof(kStrings)})));
  EXPECT_EQ(layout.at("file.f_inode"), 16);
}

TEST(CostBtfTest, RejectsMalformedInputs) {
  EXPECT_THAT(ReadLayout(""), StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(ReadLayout(std::string(24, '\0')),
              StatusIs(absl::StatusCode::kInvalidArgument));
  std::string types;
  Words(types, {0, 20U << 24, 0});
  EXPECT_THAT(ReadLayout(Btf(types, std::string(1, '\0'))),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("kind")));
  types.clear();
  Words(types, {0, 4U << 24 | 1, 0});
  EXPECT_THAT(
      ReadLayout(Btf(types, std::string(1, '\0'))),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("record")));
  EXPECT_THAT(ReadLayout(Btf("x", std::string(1, '\0'))),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("type")));
  types.clear();
  Words(types, {9, 2U << 24, 0});
  EXPECT_THAT(
      ReadLayout(Btf(types, std::string(1, '\0'))),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("offset")));
  types.clear();
  Words(types, {0, 2U << 24, 0});
  EXPECT_THAT(ReadLayout(Btf(types, "unterminated")),
              StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("name")));
  std::string truncated = Btf(types, std::string(1, '\0'));
  truncated.pop_back();
  EXPECT_THAT(
      ReadLayout(truncated),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("section")));
}

TEST(CostBtfTest, DoesNotUseBitfieldsOrUnalignedMembersAsFetchOffsets) {
  constexpr char kStrings[] = "\0file\0f_inode\0";
  for (uint32_t bits : {1U, 8U << 24 | 16U}) {
    std::string types;
    Words(types, {1, 1U << 31 | 4U << 24 | 1, 64, 6, 0, bits});
    ASSERT_OK_AND_ASSIGN(auto layout,
                         ReadLayout(Btf(types, {kStrings, sizeof(kStrings)})));
    EXPECT_FALSE(layout.contains("file.f_inode"));
  }
}

Layout Flags() {
  return {{"enum.BIO_CGROUP_ACCT", 7},
          {"enum.__REQ_META", 12},
          {"enum.REQ_OP_DISCARD", 3}};
}

std::string Event(std::string_view event, std::string_view data,
                  unsigned int pid = 10) {
  return absl::StrCat(" worker-name-", pid, " [000] ..... 1.0: ", event, ": ",
                      data, "\n");
}

std::string Open(std::string_view name) {
  return Event("file_open",
               absl::StrCat("(security_file_open) dev=265289744 ",
                            "ino=22 name_hex=", absl::BytesToHexString(name)));
}

std::string Bio(unsigned int cgroup = 21, unsigned int flags = 0,
                unsigned int op = 1, unsigned int pid = 10,
                unsigned int dev = 265289744) {
  return Event(
      "bio_queue",
      absl::StrCat("(blk_cgroup_bio_start) dev=", dev, " bytes=4096 op=", op,
                   " flags=", flags, " cgid=", cgroup),
      pid);
}

constexpr std::string_view kInode = "dev 253,16 ino 22";

TEST(CostAttributionTest,
     SubtractsEachChargedShmWriteIncludingRepeatedPageZero) {
  std::string trace = Open("db-shm");
  absl::StrAppend(&trace, Event("ext4_writepages", kInode), Bio(), Bio());
  ASSERT_OK_AND_ASSIGN(auto result,
                       AttributeWrites(trace, "253:16", 21, Flags()));
  EXPECT_EQ(result.raw_bytes, 8192);
  EXPECT_EQ(result.excluded_bytes, 8192);
  EXPECT_THAT(result.ledger, HasSubstr("253:16\t22\t64622d73686d\t4096\n"));
}

TEST(CostAttributionTest, RetainsDatabaseWalAndNonSuffixNames) {
  for (std::string_view name : {"db", "db-wal", "db-shm-suffix"}) {
    std::string trace = Open(name) + Event("ext4_writepages", kInode) + Bio();
    ASSERT_OK_AND_ASSIGN(auto result,
                         AttributeWrites(trace, "253:16", 21, Flags()));
    EXPECT_EQ(result.raw_bytes, 4096);
    EXPECT_EQ(result.excluded_bytes, 0);
  }
}

TEST(CostAttributionTest, FiltersCgroupsDevicesReadsAndAlreadyChargedSplits) {
  std::string trace = Open("db-shm") + Event("ext4_writepages", kInode) +
                      Bio(1) + Bio(21, 128) + Bio(21, 0, 0) +
                      Bio(21, 0, 1, 10, 265289760) + Bio();
  ASSERT_OK_AND_ASSIGN(auto result,
                       AttributeWrites(trace, "253:16", 21, Flags()));
  EXPECT_EQ(result.raw_bytes, 4096);
  EXPECT_EQ(result.excluded_bytes, 4096);
}

TEST(CostAttributionTest,
     LeavesMetadataOtherThreadsAndOutsideWritebackCounted) {
  std::string trace = Open("db-shm") + Event("ext4_writepages", kInode) +
                      Bio(21, 0, 4097) + Bio(21, 0, 1, 11) +
                      Event("ext4_writepages_result", kInode) + Bio();
  ASSERT_OK_AND_ASSIGN(auto result,
                       AttributeWrites(trace, "253:16", 21, Flags()));
  EXPECT_EQ(result.raw_bytes, 12288);
  EXPECT_EQ(result.excluded_bytes, 0);
  EXPECT_THAT(result.ledger, HasSubstr("<unattributed>"));
}

TEST(CostAttributionTest, DoesNotTransferANameToAReusedInode) {
  std::string trace = Open("db-shm") + Event("ext4_evict_inode", kInode) +
                      Event("ext4_writepages", kInode) + Bio();
  ASSERT_OK_AND_ASSIGN(auto result,
                       AttributeWrites(trace, "253:16", 21, Flags()));
  EXPECT_EQ(result.raw_bytes, 4096);
  EXPECT_EQ(result.excluded_bytes, 0);
}

TEST(CostAttributionTest, CountsWriteZeroesButNotDiscardLikeTheKernelCounter) {
  // enum req_op in include/linux/blk_types.h: WRITE_ZEROES=9, DISCARD=3.
  ASSERT_OK_AND_ASSIGN(
      auto result,
      AttributeWrites(Bio(21, 0, 9) + Bio(21, 0, 3), "253:16", 21, Flags()));
  EXPECT_EQ(result.raw_bytes, 4096);
  EXPECT_EQ(result.excluded_bytes, 0);
}

TEST(CostAttributionTest, RejectsMissingProbeFieldsAndBadLayout) {
  for (std::string trace :
       {Event("bio_queue", "(probe) dev=invalid"),
        Event("bio_queue", "(probe)"),
        Event("bio_queue", "(probe) dev=265289744"),
        Event("bio_queue", "(probe) dev=265289744 cgid=21"),
        Event("bio_queue", "(probe) dev=265289744 cgid=21 op=1"),
        Event("bio_queue", "(probe) dev=265289744 cgid=21 op=1 flags=0"),
        Event("file_open", "(probe) dev=265289744 ino=22 name=(fault)"),
        Event("ext4_writepages", "bad event"),
        Event("ext4_writepages", "dev invalid ino 22"),
        Event("ext4_writepages", "dev 253,invalid ino 22"),
        Event("ext4_writepages", "dev invalid,16 ino 22"),
        Event("ext4_writepages", "dev 253,16 ino invalid")}) {
    EXPECT_THAT(AttributeWrites(trace, "253:16", 21, Flags()),
                StatusIs(absl::StatusCode::kInvalidArgument));
  }
  EXPECT_THAT(AttributeWrites("", "", 21, {}),
              StatusIs(absl::StatusCode::kInvalidArgument));
  Layout invalid = Flags();
  invalid["enum.BIO_CGROUP_ACCT"] = 16;
  EXPECT_THAT(AttributeWrites("", "", 21, invalid),
              StatusIs(absl::StatusCode::kInvalidArgument));
  invalid = Flags();
  invalid["enum.__REQ_META"] = 32;
  EXPECT_THAT(AttributeWrites("", "", 21, invalid),
              StatusIs(absl::StatusCode::kInvalidArgument));
  ASSERT_OK_AND_ASSIGN(auto empty,
                       AttributeWrites("# header\n", "", 21, Flags()));
  EXPECT_EQ(empty.raw_bytes, 0);
}

}  // namespace
}  // namespace dcfs::cost
