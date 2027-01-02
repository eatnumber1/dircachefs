// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/metadata_cache.h"

#include <fcntl.h>
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <limits>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/time/time.h"
#include "bedrock/clock_reading.h"
#include "bedrock/ret_check.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/disk_wait.h"
#include "dcfs/file_handle.h"
#include "dcfs/handle_identity.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/protocol_events.h"
#include "dcfs/rename_plan.h"
#include "dcfs/subvolume.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/testonly/cache_rows.h"
#include "dcfs/testonly/phase1_order_log.h"
#include "dcfs/time_convert.h"
#include "dcfs/written_files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "sqlite3.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::Eq;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Ne;
using ::testing::Not;
using ::testing::Optional;

// The identity of a subvolume of tree id `tree` (chosen: a generation that
// is the tree id's, distinct for each, as dcfs/subvolume.h derives a
// distinct one from each uuid).
SubvolumeIdentity Sub(uint64_t tree) {
  return {.nodeid = kSubvolumeNodeidBase + tree,
          .generation = static_cast<uint32_t>(tree)};
}

constexpr int64_t kBtimeSeconds = -5;
constexpr uint32_t kBtimeNanoseconds = 123;
constexpr int64_t kNanosPerSecond = 1'000'000'000;

// The time `seconds` and `nanoseconds` after the epoch: a birth, access,
// modification or change time as the cache holds it.
absl::Time TimeAt(int64_t seconds, int64_t nanoseconds) {
  return absl::FromUnixSeconds(seconds) + absl::Nanoseconds(nanoseconds);
}

TEST(KnownBtimeTest, ReportedBirthTimeIsKnown) {
  struct statx stx{};
  stx.stx_mask = STATX_BTIME;
  stx.stx_btime = {
      .tv_sec = kBtimeSeconds, .tv_nsec = kBtimeNanoseconds, .__reserved = 0};
  EXPECT_THAT(KnownBtime(stx),
              Optional(Eq(TimeAt(kBtimeSeconds, kBtimeNanoseconds))));
}

TEST(KnownBtimeTest, ReportedEpochIsKnown) {
  struct statx stx{};
  stx.stx_mask = STATX_BTIME;
  EXPECT_THAT(KnownBtime(stx), Optional(Eq(absl::UnixEpoch())));
}

TEST(KnownBtimeTest, ReportedInt64EndsAreHeldExactly) {
  struct statx stx{};
  stx.stx_mask = STATX_BTIME;
  stx.stx_btime = {
      .tv_sec = INT64_MAX, .tv_nsec = kNanosPerSecond - 1, .__reserved = 0};
  EXPECT_THAT(KnownBtime(stx),
              Optional(Eq(TimeAt(INT64_MAX, kNanosPerSecond - 1))));
  stx.stx_btime = {.tv_sec = INT64_MIN, .tv_nsec = 0, .__reserved = 0};
  EXPECT_THAT(KnownBtime(stx), Optional(Eq(TimeAt(INT64_MIN, 0))));
}

struct ReportedBtime {
  std::string_view name;
  uint32_t mask;
  uint32_t nanoseconds;
};

class UnknownBtimeTest : public testing::TestWithParam<ReportedBtime> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(UnknownBtimeTest, IsNoBirthTime) {
  struct statx stx{};
  stx.stx_mask = GetParam().mask;
  stx.stx_btime = {.tv_sec = kBtimeSeconds,
                   .tv_nsec = GetParam().nanoseconds,
                   .__reserved = 0};
  EXPECT_THAT(KnownBtime(stx), Eq(std::nullopt));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, UnknownBtimeTest,
    testing::Values(
        // The kernel copies the filesystem's tv_nsec into statx unchecked: ext4
        // can decode one of a second or more from a corrupt inode
        // (fs/ext4/ext4.h:909, Linux v7.3-rc7, ext4_decode_extra_time) and
        // cp_statx passes it on (fs/stat.c:722); a reply that does is no birth
        // time, and unknown agrees with anything (BtimesAgree) as an unreported
        // one does, instead of a saturated time that could.
        ReportedBtime{"ReportedNanosecondsOfASecondOrMoreAreUnknown",
                      STATX_BTIME, kNanosPerSecond},
        ReportedBtime{"UnreportedPoisonedBirthTimeIsUnknown", STATX_BASIC_STATS,
                      kBtimeNanoseconds}),
    bedrock::CaseName());

TEST(KnownBtimeTest, UnreportedZeroBirthTimeIsUnknown) {
  struct statx stx{};
  stx.stx_mask = STATX_BASIC_STATS;
  EXPECT_THAT(KnownBtime(stx), Eq(std::nullopt));
}

TEST(BtimesAgreeTest, TwoUnknownBirthTimesAgree) {
  EXPECT_TRUE(BtimesAgree(std::nullopt, std::nullopt));
}

TEST(BtimesAgreeTest, AnUnknownBirthTimeAgreesWithAnyKnownValue) {
  absl::Time btime = TimeAt(kBtimeSeconds, kBtimeNanoseconds);
  EXPECT_TRUE(BtimesAgree(std::nullopt, btime));
  EXPECT_TRUE(BtimesAgree(btime, std::nullopt));
  EXPECT_TRUE(BtimesAgree(std::nullopt, absl::UnixEpoch()));
  EXPECT_TRUE(BtimesAgree(absl::UnixEpoch(), std::nullopt));
}

TEST(BtimesAgreeTest, EqualKnownBirthTimesAgree) {
  absl::Time btime = TimeAt(kBtimeSeconds, kBtimeNanoseconds);
  EXPECT_TRUE(BtimesAgree(btime, btime));
}

TEST(BtimesAgreeTest, TwoKnownEpochsAgree) {
  EXPECT_TRUE(BtimesAgree(absl::UnixEpoch(), absl::UnixEpoch()));
}

TEST(BtimesAgreeTest, DifferentSecondsDisagree) {
  absl::Time a = TimeAt(kBtimeSeconds, kBtimeNanoseconds);
  absl::Time b = TimeAt(kBtimeSeconds + 1, kBtimeNanoseconds);
  EXPECT_FALSE(BtimesAgree(a, b));
  EXPECT_FALSE(BtimesAgree(b, a));
}

TEST(BtimesAgreeTest, DifferentNanosecondsDisagree) {
  absl::Time a = TimeAt(kBtimeSeconds, kBtimeNanoseconds);
  absl::Time b = TimeAt(kBtimeSeconds, kBtimeNanoseconds + 1);
  EXPECT_FALSE(BtimesAgree(a, b));
  EXPECT_FALSE(BtimesAgree(b, a));
}

// Exact to the nanosecond at the ends of the range too: the last
// nanosecond of the last second is not the one before it.
TEST(BtimesAgreeTest, ABirthTimeAtAnInt64EndIsExact) {
  absl::Time last = TimeAt(INT64_MAX, kNanosPerSecond - 1);
  absl::Time before = TimeAt(INT64_MAX, kNanosPerSecond - 2);
  EXPECT_TRUE(BtimesAgree(last, last));
  EXPECT_FALSE(BtimesAgree(last, before));
  EXPECT_FALSE(BtimesAgree(before, last));
  absl::Time first = TimeAt(INT64_MIN, 0);
  absl::Time after = TimeAt(INT64_MIN, 1);
  EXPECT_TRUE(BtimesAgree(first, first));
  EXPECT_FALSE(BtimesAgree(first, after));
  EXPECT_FALSE(BtimesAgree(after, first));
}

TEST(BtimesAgreeTest, KnownEpochDisagreesWithKnownNonzeroBirthTime) {
  absl::Time btime = TimeAt(kBtimeSeconds, kBtimeNanoseconds);
  EXPECT_FALSE(BtimesAgree(absl::UnixEpoch(), btime));
  EXPECT_FALSE(BtimesAgree(btime, absl::UnixEpoch()));
}

constexpr uint64_t kRootIno = 2;

FileHandle Handle(std::string_view bytes, int handle_type = 1) {
  return FileHandle{
      .handle_type = handle_type,
      .bytes = std::vector<uint8_t>(bytes.begin(), bytes.end()),
  };
}

// The fabricated statx's times, distinct per field so tests can tell them
// apart (the nanoseconds of Stx's statx; GetAttr and the reply boundary
// carry them through unchanged).
constexpr int64_t kStxAtimeSeconds = 1'700'000'001;
constexpr int64_t kStxAtimeNanoseconds = 111;
constexpr int64_t kStxMtimeSeconds = 1'700'000'002;
constexpr int64_t kStxMtimeNanoseconds = 222;
constexpr int64_t kStxCtimeSeconds = 1'700'000'003;
constexpr int64_t kStxCtimeNanoseconds = 333;

// The times a statx carries, as the cache holds them (written out here, not
// through StatxTimes, which the tests check).
StatxTimeSet TimesOf(const struct statx &stx) {
  return {.atime = TimeAt(stx.stx_atime.tv_sec, stx.stx_atime.tv_nsec),
          .mtime = TimeAt(stx.stx_mtime.tv_sec, stx.stx_mtime.tv_nsec),
          .ctime = TimeAt(stx.stx_ctime.tv_sec, stx.stx_ctime.tv_nsec)};
}

// What Stx's other fields hold at seed 0; that they differ is all that counts.
constexpr uint32_t kStxLinks = 3;
constexpr uint32_t kStxUid = 1000;
constexpr uint32_t kStxGid = 2000;
constexpr uint32_t kStxRdevMajor = 8;
constexpr uint32_t kStxRdevMinor = 17;
constexpr uint64_t kStxSize = uint64_t{1} << 40;
constexpr uint64_t kStxBlocks = 4096;
constexpr uint32_t kStxBlockSize = 512;
// The birth time is before the epoch, by this and the inode number.
constexpr int64_t kStxBtimeSeconds = -5;
constexpr uint32_t kStxBtimeNanoseconds = 999'999'999;

// A fabricated statx with a distinct value in every field Upsert/UpdateAttr
// store, derived from `ino` and `seed` so tests can tell versions apart.
struct statx Stx(uint64_t ino, mode_t mode, int64_t seed = 0) {
  // `seed` for the unsigned fields: a negative one takes from them, modulo
  // their width.
  auto seed32 = static_cast<uint32_t>(seed);
  auto seed64 = static_cast<uint64_t>(seed);
  struct statx stx{};
  stx.stx_mask = STATX_BASIC_STATS | STATX_BTIME;
  stx.stx_ino = ino;
  stx.stx_mode = static_cast<uint16_t>(mode);  // type and permission bits fit.
  stx.stx_nlink = kStxLinks + seed32;
  stx.stx_uid = kStxUid + seed32;
  stx.stx_gid = kStxGid + seed32;
  stx.stx_rdev_major = kStxRdevMajor;
  stx.stx_rdev_minor = kStxRdevMinor + seed32;
  stx.stx_size = kStxSize + seed64;
  stx.stx_blocks = kStxBlocks + seed64;
  stx.stx_blksize = kStxBlockSize;
  stx.stx_atime = {.tv_sec = kStxAtimeSeconds + seed,
                   .tv_nsec = kStxAtimeNanoseconds,
                   .__reserved = 0};
  stx.stx_mtime = {.tv_sec = kStxMtimeSeconds + seed,
                   .tv_nsec = kStxMtimeNanoseconds,
                   .__reserved = 0};
  stx.stx_ctime = {.tv_sec = kStxCtimeSeconds + seed,
                   .tv_nsec = kStxCtimeNanoseconds,
                   .__reserved = 0};
  // Not derived from `seed`: an object's birth time never changes, and
  // UpsertInode treats a different one as a different object.
  stx.stx_btime = {.tv_sec = kStxBtimeSeconds - static_cast<int64_t>(ino),
                   .tv_nsec = kStxBtimeNanoseconds,
                   .__reserved = 0};
  return stx;
}

absl::StatusOr<int64_t> CountRows(sqlite3::Connection &db,
                                  std::string_view from_where) {
  ASSIGN_OR_RETURN(
      sqlite3::Statement * stmt,
      db.Prepared(absl::StrCat("SELECT COUNT(*) FROM ", from_where)));
  ASSIGN_OR_RETURN(bool has_row, stmt->Step());
  RET_CHECK(has_row);
  int64_t count = stmt->Column<int64_t>(0);
  RETURN_IF_ERROR(stmt->Reset());
  return count;
}

std::vector<std::string> ListNames(Context &ctx, InodeId dir,
                                   int64_t cursor = 0) {
  std::vector<std::string> names;
  absl::Status status =
      ListDir(ctx, dir, cursor, [&](std::string_view name, InodeId, int64_t) {
        names.emplace_back(name);
        return true;
      });
  EXPECT_THAT(status, IsOk());
  return names;
}

// The offsets of `dir`'s names, in the order of its listing.
std::vector<int64_t> ListCursors(Context &ctx, InodeId dir) {
  std::vector<int64_t> cursors;
  absl::Status status =
      ListDir(ctx, dir, 0, [&](std::string_view, InodeId, int64_t cursor) {
        cursors.push_back(cursor);
        return true;
      });
  EXPECT_THAT(status, IsOk());
  return cursors;
}

// Runs `fn` and returns how many SQLite virtual-machine instructions it
// executed, via a progress handler called at every instruction. A stable
// measure of the work the database did (rows scanned, rows sorted), unlike
// time, so a test can assert that a query does not scan or sort a whole
// directory.
template <typename Fn>
int64_t CountVmInstructions(sqlite3::Connection &db, Fn &&fn) {
  int64_t count = 0;
  sqlite3_progress_handler(
      db.Get(), 1,
      [](void *arg) {
        ++*static_cast<int64_t *>(arg);
        return 0;
      },
      &count);
  std::forward<Fn>(fn)();
  sqlite3_progress_handler(db.Get(), 0, nullptr, nullptr);
  return count;
}

// Matches a LookupResult of `kind`.
auto IsLookup(LookupResult::Kind kind) {
  return Field("kind", &LookupResult::kind, kind);
}
// Matches a LookupResult that found `id`.
auto IsFoundAs(InodeId id) {
  return AllOf(IsLookup(LookupResult::Kind::kFound),
               Field("id", &LookupResult::id, id));
}

// The plan of a rename without flags that succeeds.
RenamePlan PlanOf(InodeId parent, InodeId newparent, InodeId src,
                  std::optional<InodeId> dst) {
  std::optional<RenamePlan> plan = PlanRename(
      {.parent = parent, .newparent = newparent, .src = src, .dst = dst},
      /*flags=*/0);
  EXPECT_TRUE(plan.has_value()) << "the rename is planned";
  return plan.has_value() ? *plan : RenamePlan();
}

// A source that takes the access time (TouchAtime).
absl::StatusOr<bool> Stamps() { return true; }

// TouchAtime for a test, which holds no lock.
absl::StatusOr<AtimeTouch> Touch(
    Context &ctx, InodeId id, struct timespec now,
    absl::FunctionRef<absl::StatusOr<bool>()> source_stamps) {
  AssertMayWaitForDisk();
  return TouchAtime(ctx, id, now,
                    DiskRef<absl::StatusOr<bool>()>(source_stamps));
}

class MetadataCacheTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(std::string dir,
                         MakeTempDirectory(::testing::TempDir(), "cache_"));
    ASSERT_OK_AND_ASSIGN(db_,
                         OpenCacheDatabase(absl::StrCat(dir, "/cache.sqlite")));
    ASSERT_THAT(Migrate(db_, RootIdentity{.backing_ino = kRootIno,
                                          .backing_gen = 0,
                                          .btime = std::nullopt}),
                IsOk());
  }

  static constexpr mode_t kFileMode = S_IFREG | 0644;

  // Creates a row for (ino, gen) with a handle derived from `ino`.
  absl::StatusOr<UpsertResult> Make(uint64_t ino, mode_t mode = kFileMode,
                                    uint64_t gen = 0) {
    return UpsertInode(ctx_, BeginFill(ctx_), Handle(absl::StrCat("h", ino)),
                       Stx(ino, mode), gen, StatOnDisk::kNotKnownToDiffer);
  }

  // Creates a directory row linked as (parent, name).
  absl::StatusOr<InodeId> MakeDir(InodeId parent, std::string_view name,
                                  uint64_t ino) {
    ASSIGN_OR_RETURN(UpsertResult r, Make(ino, S_IFDIR | 0755));
    RETURN_IF_ERROR(LinkDentry(ctx_, parent, name, r.id));
    RETURN_IF_ERROR(MarkDirComplete(ctx_, r.id, false));
    return r.id;
  }

  // A whole sync point's worth of clearing, with nothing running between
  // its two halves (as SyncBacking minus the syncfs).
  absl::Status SyncClear(std::span<const InodeId> keep = {}) {
    return ClearDirty(ctx_, BeginSync(ctx_), keep);
  }

  // Links names "e0" .. "e<count-1>" to `child` in `dir` with one SQL
  // statement (thousands of LinkDentry calls exhaust the 256 MB ASan guest
  // through allocator quarantine).
  absl::Status FillDirectory(InodeId dir, int count, InodeId child) {
    return db_.ExecScript(absl::StrCat(
        "WITH RECURSIVE n(i) AS (SELECT 0 UNION ALL SELECT i + 1 FROM n "
        "WHERE i < ",
        count - 1,
        ") "
        "INSERT INTO dentries (parent, name, state, inode) "
        "SELECT ",
        dir, ", CAST('e' || i AS BLOB), 'present', ", child, " FROM n"));
  }

  sqlite3::Connection db_;
  MountFds mounts_;
  // Fixed seed: generations are random, but tests should be reproducible.
  absl::BitGen bitgen_{std::seed_seq{4, 10}};
  Context ctx_{.db = db_, .mounts = mounts_, .rng = bitgen_};
};

// "mp" with "x", which is "y" outside too, "l", a symlink, and "sub", which has
// "old"; "d" with "f"; an object that no name leads to; and one with a link
// that the cache has no name of. All attributes and listings are known.
class SidesTest : public MetadataCacheTest {
 protected:
  void SetUp() override {
    MetadataCacheTest::SetUp();
    ASSERT_OK_AND_ASSIGN(mp_, MakeDir(kRootInode, "mp", 20));
    ASSERT_OK_AND_ASSIGN(sub_, MakeDir(mp_, "sub", 21));
    ASSERT_OK_AND_ASSIGN(d_, MakeDir(kRootInode, "d", 22));
    ASSERT_OK_AND_ASSIGN(x_, MakeFile(23, {{mp_, "x"}, {kRootInode, "y"}}));
    ASSERT_OK_AND_ASSIGN(old_, MakeFile(24, {{sub_, "old"}}));
    ASSERT_OK_AND_ASSIGN(f_, MakeFile(25, {{d_, "f"}}));
    ASSERT_OK_AND_ASSIGN(l_, MakeFile(26, {{mp_, "l"}}, S_IFLNK | 0777));
    ASSERT_THAT(SetSymlink(ctx_, l_, "target"), IsOk());
    ASSERT_OK_AND_ASSIGN(unnamed_, MakeFile(27, {{d_, "gone"}}));
    std::string gone = "gone";
    ASSERT_THAT(MarkUnknown(ctx_, d_, {&gone, 1}), IsOk());
    ASSERT_OK_AND_ASSIGN(linked_, MakeFile(28, {{d_, "linked"}}));
    ASSERT_THAT(UpdateAttr(ctx_, linked_, WithLinks(28, S_IFREG | 0644, 2)),
                IsOk());
    for (InodeId dir : {kRootInode, mp_, sub_, d_}) {
      ASSERT_THAT(MarkDirComplete(ctx_, dir, true), IsOk());
    }
  }

  static constexpr mode_t kFile = S_IFREG | 0644;
  static struct statx WithLinks(uint64_t ino, mode_t mode, uint32_t links) {
    struct statx stx = Stx(ino, mode);
    stx.stx_nlink = links;
    return stx;
  }
  // An object with a link for each of `names`, and an xattr.
  absl::StatusOr<InodeId> MakeFile(uint64_t ino,
                                   const std::vector<NamedIn> &names,
                                   mode_t mode = kFile) {
    ASSIGN_OR_RETURN(
        UpsertResult made,
        UpsertInode(ctx_, BeginFill(ctx_), Handle(absl::StrCat("h", ino)),
                    WithLinks(ino, mode, static_cast<uint32_t>(names.size())),
                    0, StatOnDisk::kNotKnownToDiffer));
    RETURN_IF_ERROR(ReplaceXattrs(ctx_, made.id, {{{"user.a", "a"}}}));
    for (const NamedIn &name : names) {
      RETURN_IF_ERROR(LinkDentry(ctx_, name.parent, name.name, made.id));
    }
    return made.id;
  }

  InodeId mp_ = 0, sub_ = 0, d_ = 0;
  InodeId x_ = 0, old_ = 0, f_ = 0, l_ = 0, unnamed_ = 0, linked_ = 0;
};

TEST_F(SidesTest, WhatTheNamesDoNotShowToBeOutsideIsListed) {
  EXPECT_THAT(ListNotShownOutside(ctx_, {"mp"}),
              IsOkAndHolds(ElementsAreArray(absl::btree_set<InodeId>{
                  mp_, sub_, x_, old_, l_, unnamed_, linked_})));
  EXPECT_THAT(ListNotShownOutside(ctx_, {"d", "no such name"}),
              IsOkAndHolds(ElementsAreArray(
                  absl::btree_set<InodeId>{d_, f_, unnamed_, linked_})));
  // None: only what no name leads to, or a name that is missing.
  EXPECT_THAT(ListNotShownOutside(ctx_, {}),
              IsOkAndHolds(ElementsAreArray(
                  absl::btree_set<InodeId>{unnamed_, linked_})));
}

// The names of what a recovery is about to forget show nothing (formal/
// README.md, "The names below model"): not of a directory what is in it either.
TEST_F(SidesTest, ANameThatAPowerLossMayHaveUndoneShowsNothing) {
  ASSERT_THAT(MarkDirty(ctx_, {{d_}}), IsOk());
  EXPECT_THAT(HasDoubtedRow(ctx_), IsOkAndHolds(true));
  EXPECT_THAT(ListNotShownOutside(ctx_, {}),
              IsOkAndHolds(ElementsAreArray(
                  absl::btree_set<InodeId>{d_, f_, unnamed_, linked_})));
  ASSERT_THAT(CarryDirty(ctx_), IsOkAndHolds(1));
  EXPECT_THAT(HasDoubtedRow(ctx_), IsOkAndHolds(false));
  EXPECT_THAT(ListNotShownOutside(ctx_, {}),
              IsOkAndHolds(ElementsAreArray(
                  absl::btree_set<InodeId>{unnamed_, linked_})));
}

TEST_F(SidesTest, WhatIsForgottenKeepsItsRowMarkAndTarget) {
  ASSERT_THAT(MarkDirty(ctx_, {{x_, sub_}}), IsOk());
  ASSERT_THAT(ForgetSides(ctx_, {{mp_, sub_, x_, l_}}), IsOk());
  for (InodeId id : {mp_, sub_, x_, l_}) {
    SCOPED_TRACE(id);
    ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, id));
    EXPECT_FALSE(attr.valid);
    EXPECT_THAT(KnownOutside(ctx_, id), IsOkAndHolds(false));
    EXPECT_THAT(GetXattr(ctx_, id, "user.a"), IsOkAndHolds(std::nullopt));
  }
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(sub_, x_)));
  EXPECT_THAT(CachedReadlink(ctx_, l_), IsOkAndHolds("target"));
  for (InodeId dir : {mp_, sub_}) {
    EXPECT_THAT(IsDirComplete(ctx_, dir), IsOkAndHolds(false));
  }
  EXPECT_THAT(CachedLookup(ctx_, mp_, "sub"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
  // Its other name leads to the same row.
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "y"), IsOkAndHolds(IsFoundAs(x_)));
  ASSERT_OK_AND_ASSIGN(CachedAttr other, GetAttr(ctx_, f_));
  EXPECT_TRUE(other.valid);
  EXPECT_THAT(KnownOutside(ctx_, f_), IsOkAndHolds(true));
}

// Whichever statement of it the database refuses, nothing is forgotten by
// halves: here each instruction of SQLite's in turn is interrupted, until the
// one after the last.
TEST_F(SidesTest, SidesAreForgottenWholeOrNotAtAll) {
  constexpr int kMostInstructions = 10000;
  int interrupted = 0;
  // (Below 0 once the rollback has run.)
  for (int left = 0; left <= 0 && interrupted < kMostInstructions;) {
    left = ++interrupted;
    sqlite3_progress_handler(
        db_.Get(), 1,
        [](void *absl_nullable arg) {
          return --*static_cast<int *>(arg) == 0 ? 1 : 0;
        },
        &left);
    absl::Status forgotten = ForgetSides(ctx_, {{mp_, sub_}});
    sqlite3_progress_handler(db_.Get(), 0, nullptr, nullptr);
    // An interrupted BEGIN may have begun.
    if (sqlite3_get_autocommit(db_.Get()) == 0) {
      ASSERT_THAT(db_.ExecScript("ROLLBACK"), IsOk());
    }
    // (All of it, too, if only the end of the commit was interrupted.)
    ASSERT_OK_AND_ASSIGN(bool known, KnownOutside(ctx_, mp_));
    EXPECT_THAT(IsDirComplete(ctx_, sub_), IsOkAndHolds(known));
    if (left <= 0) continue;
    EXPECT_FALSE(known);
    EXPECT_THAT(forgotten, IsOk());
  }
  EXPECT_LT(interrupted, kMostInstructions);
}

// While there are names, a row keeps attributes and xattrs only once as many
// names lead to it as it has links, and the record that shows it comes with the
// mark that proves it (rule C).
TEST_F(SidesTest, OnlyWhatIsShownToBeOutsideIsRecorded) {
  ctx_.mountpoints.names.insert("mp");
  ASSERT_THAT(NoteInRoot(ctx_, "mp", mp_), IsOk());
  ASSERT_THAT(ForgetSides(ctx_, {{x_, f_, d_}}), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, d_, "f", f_), IsOk());

  ASSERT_THAT(UpdateAttr(ctx_, x_, WithLinks(23, S_IFREG | 0644, 3)), IsOk());
  EXPECT_THAT(KnownOutside(ctx_, x_), IsOkAndHolds(false));
  ASSERT_THAT(ReplaceXattrs(ctx_, x_, {{{"user.a", "b"}}}), IsOk());
  ASSERT_THAT(CachedSetXattr(ctx_, x_, "user.b", "b"), IsOk());
  ASSERT_THAT(CachedRemoveXattr(ctx_, x_, "user.c"), IsOk());
  for (std::string_view name : {"user.a", "user.b", "user.c"}) {
    EXPECT_THAT(GetXattr(ctx_, x_, name), IsOkAndHolds(std::nullopt)) << name;
  }
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(IsEmpty()));

  ASSERT_THAT(UpdateAttr(ctx_, f_, WithLinks(25, S_IFREG | 0644, 1)), IsOk());
  EXPECT_THAT(KnownOutside(ctx_, f_), IsOkAndHolds(true));
  ASSERT_THAT(UpdateAttr(ctx_, d_, Stx(22, S_IFDIR | 0755)), IsOk());
  EXPECT_THAT(KnownOutside(ctx_, d_), IsOkAndHolds(true));
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(d_, f_)));
  // Of what is known already another record needs none.
  ASSERT_THAT(db_.Exec("DELETE FROM dirty"), IsOk());
  ASSERT_THAT(UpdateAttr(ctx_, f_, WithLinks(25, S_IFREG | 0600, 1)), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(IsEmpty()));
}

// What rule C's mark waits for (formal/README.md).
TEST_F(SidesTest, TheFirstRecordsMarkGoesByTheFilesystem) {
  ctx_.mountpoints.taken_out = true;
  auto needs_after_a_record = [&](SyncScheme scheme, InodeId id,
                                  const struct statx &stx) {
    ctx_.filesystem.sync_scheme = scheme;
    EXPECT_THAT(ForgetSides(ctx_, {{id}}), IsOk());
    EXPECT_THAT(db_.Exec("DELETE FROM dirty"), IsOk());
    EXPECT_THAT(UpdateAttr(ctx_, id, stx), IsOk());
    std::vector<DirtyNeeds> needs;
    absl::StatusOr<sqlite3::Statement *> row =
        db_.Prepared("SELECT needs FROM dirty");
    EXPECT_THAT(row, IsOk());
    EXPECT_THAT((*row)->ForEachRow([&](sqlite3::Statement &r) {
      needs.push_back(static_cast<DirtyNeeds>(r.Column<int64_t>(0)));
      return absl::OkStatus();
    }),
                IsOk());
    return needs;
  };
  constexpr uint64_t kFileIno = 25;
  constexpr uint64_t kSymlinkIno = 26;
  constexpr uint64_t kDirectoryIno = 22;
  constexpr mode_t kSymlink = S_IFLNK | 0777;
  constexpr mode_t kDirectory = S_IFDIR | 0755;
  struct statx file = WithLinks(kFileIno, kFile, 1);
  struct statx symlink = WithLinks(kSymlinkIno, kSymlink, 1);
  struct statx directory = Stx(kDirectoryIno, kDirectory);
  for (SyncScheme scheme :
       {SyncScheme::kEachObjectAndAsk, SyncScheme::kOneCommit,
        SyncScheme::kOneCommitProvedLater}) {
    SCOPED_TRACE(static_cast<int>(scheme));
    EXPECT_THAT(needs_after_a_record(scheme, f_, file),
                ElementsAre(DirtyNeeds::kWritten));
    EXPECT_THAT(needs_after_a_record(scheme, l_, symlink),
                ElementsAre(DirtyNeeds::kChanged));
    EXPECT_THAT(needs_after_a_record(scheme, d_, directory),
                ElementsAre(DirtyNeeds::kChanged));
  }
  for (auto [id, stx] : {std::pair(f_, file), std::pair(l_, symlink),
                         std::pair(d_, directory)}) {
    EXPECT_THAT(needs_after_a_record(SyncScheme::kEachObject, id, stx),
                ElementsAre(DirtyNeeds::kFailed));
  }
}

// The start finds a mountpoint's row by the backing directory's identity,
// whether or not a name leads to it (RowOfBackingObject): never a row left
// from another object whose inode number the directory reuses (an olddir
// removed while dcfs was stopped, its number given to the new .snapraid),
// which would then be served as the mountpoint's empty directory.
TEST_F(MetadataCacheTest, RowOfBackingObjectTakesNoReusedNumber) {
  constexpr uint64_t kReused = 30;  // MakeDir's handle is "h30"
  constexpr mode_t kDir = S_IFDIR | 0755;
  constexpr int64_t kLater = 1000;  // seconds after olddir's birth
  ASSERT_OK_AND_ASSIGN(InodeId olddir, MakeDir(kRootInode, "olddir", kReused));
  // .snapraid, made with the same inode number: another handle (the
  // backing encodes its own generation there), another birth time.
  struct statx snapraid = Stx(kReused, kDir);
  snapraid.stx_btime.tv_sec += kLater;
  EXPECT_THAT(RowOfBackingObject(ctx_, Handle("h30-reused"), 0, snapraid),
              IsOkAndHolds(std::nullopt));
  // The same object: its row.
  EXPECT_THAT(RowOfBackingObject(ctx_, Handle("h30"), 0, Stx(kReused, kDir)),
              IsOkAndHolds(Optional(olddir)));
}

TEST_F(MetadataCacheTest, UpsertCreatesThenUpdatesSameIdentity) {
  ASSERT_OK_AND_ASSIGN(UpsertResult first, Make(10));
  EXPECT_TRUE(first.created);
  EXPECT_NE(first.id, kRootInode);
  EXPECT_NE(first.fuse_gen, 0u);

  // Same identity and handle, new attributes: same row, updated in place.
  ASSERT_THAT(MarkAttrsUnknown(ctx_, first.id), IsOk());
  ASSERT_OK_AND_ASSIGN(
      UpsertResult second,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h10"), Stx(10, S_IFREG, 5), 0,
                  StatOnDisk::kNotKnownToDiffer));
  EXPECT_FALSE(second.created);
  EXPECT_EQ(second.id, first.id);
  EXPECT_EQ(second.fuse_gen, first.fuse_gen);

  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, first.id));
  EXPECT_TRUE(attr.valid);
  EXPECT_EQ(attr.st.st_uid, 1005u);
  EXPECT_THAT(GetGeneration(ctx_, first.id), IsOkAndHolds(first.fuse_gen));
}

// Audit F5/F6: (device, ino, generation) alone does not identify an object.
// The generation is 0 for symlinks and special files (and everything on a
// filesystem without FS_IOC_GETVERSION), and btrfs can reissue an identical
// handle after its own power loss; the stored handle bytes and the birth
// time tell those apart.
TEST_F(MetadataCacheTest, DifferentHandleOrBirthTimeIsANewObject) {
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", 20));
  ASSERT_OK_AND_ASSIGN(UpsertResult old, Make(30, S_IFLNK | 0777));
  ASSERT_THAT(LinkDentry(ctx_, dir, "s", old.id), IsOk());
  ASSERT_THAT(SetSymlink(ctx_, old.id, "old-target"), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, dir, true), IsOk());

  // Same (device, ino, gen 0), different handle bytes (the backing
  // filesystem encodes its own generation there).
  ASSERT_OK_AND_ASSIGN(
      UpsertResult by_handle,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h30-reborn"),
                  Stx(30, S_IFLNK | 0777), 0, StatOnDisk::kNotKnownToDiffer));
  EXPECT_TRUE(by_handle.created);
  EXPECT_NE(by_handle.id, old.id);
  EXPECT_NE(by_handle.fuse_gen, old.fuse_gen);
  EXPECT_THAT(GetAttr(ctx_, old.id), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(CachedReadlink(ctx_, by_handle.id),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(CachedLookup(ctx_, dir, "s"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
  EXPECT_THAT(IsDirComplete(ctx_, dir), IsOkAndHolds(false));
  EXPECT_THAT(GetHandle(ctx_, by_handle.id),
              IsOkAndHolds(Handle("h30-reborn")));

  // Same (device, ino, gen) and identical handle bytes, different birth
  // time.
  constexpr uint64_t kIno = 30;
  constexpr mode_t kForAll = 0777;
  struct statx reborn = Stx(kIno, S_IFLNK | kForAll);
  ++reborn.stx_btime.tv_sec;
  ASSERT_OK_AND_ASSIGN(UpsertResult by_btime,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h30-reborn"),
                                   reborn, 0, StatOnDisk::kNotKnownToDiffer));
  EXPECT_TRUE(by_btime.created);
  EXPECT_NE(by_btime.id, by_handle.id);
  EXPECT_THAT(GetAttr(ctx_, by_handle.id),
              StatusIs(absl::StatusCode::kNotFound));

  // A birth time unknown on either side (the reply sets no STATX_BTIME bit;
  // the stored row's is NULL) agrees, per BtimesAgree.
  struct statx no_btime = reborn;
  no_btime.stx_mask &= ~STATX_BTIME;
  no_btime.stx_btime = {};
  ASSERT_OK_AND_ASSIGN(UpsertResult same,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h30-reborn"),
                                   no_btime, 0, StatOnDisk::kNotKnownToDiffer));
  EXPECT_FALSE(same.created);
  EXPECT_EQ(same.id, by_btime.id);
  ASSERT_OK_AND_ASSIGN(UpsertResult again,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h30-reborn"),
                                   reborn, 0, StatOnDisk::kNotKnownToDiffer));
  EXPECT_FALSE(again.created);
  EXPECT_EQ(again.id, by_btime.id);
}

TEST_F(MetadataCacheTest, HardLinksShareOneRow) {
  ASSERT_OK_AND_ASSIGN(InodeId a, MakeDir(kRootInode, "a", 20));
  ASSERT_OK_AND_ASSIGN(InodeId b, MakeDir(kRootInode, "b", 21));
  ASSERT_OK_AND_ASSIGN(UpsertResult file, Make(30));
  ASSERT_THAT(LinkDentry(ctx_, a, "one", file.id), IsOk());

  // Discovering the second link re-upserts the same backing identity.
  ASSERT_OK_AND_ASSIGN(UpsertResult again, Make(30));
  EXPECT_FALSE(again.created);
  EXPECT_EQ(again.id, file.id);
  ASSERT_THAT(LinkDentry(ctx_, b, "two", again.id), IsOk());

  EXPECT_THAT(CachedLookup(ctx_, a, "one"), IsOkAndHolds(IsFoundAs(file.id)));
  EXPECT_THAT(CachedLookup(ctx_, b, "two"), IsOkAndHolds(IsFoundAs(file.id)));
  EXPECT_THAT(CountRows(db_, "inodes WHERE backing_ino = 30"), IsOkAndHolds(1));
}

TEST_F(MetadataCacheTest, NegativeEntries) {
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "x"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
  ASSERT_THAT(SetNegative(ctx_, kRootInode, "x"), IsOk());
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "x"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));

  ASSERT_OK_AND_ASSIGN(UpsertResult file, Make(30));
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "x", file.id), IsOk());
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "x"),
              IsOkAndHolds(IsFoundAs(file.id)));

  // And back: a negative entry replaces a positive one.
  ASSERT_THAT(SetNegative(ctx_, kRootInode, "x"), IsOk());
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "x"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "never"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));

  // Names are byte strings, including embedded NULs.
  std::string odd = {'a', '\0', 'b', '\xff'};
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, odd, file.id), IsOk());
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, odd),
              IsOkAndHolds(IsFoundAs(file.id)));
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "a"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));

  EXPECT_THAT(SetNegative(ctx_, 999, "x"),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(LinkDentry(ctx_, kRootInode, "y", 999),
              StatusIs(absl::StatusCode::kNotFound));
}

// What a rename records: its phase 1 made both names unknown.
TEST_F(MetadataCacheTest, ANamePutOnAnotherObjectLeadsToThat) {
  ASSERT_OK_AND_ASSIGN(InodeId a, MakeDir(kRootInode, "a", 20));
  ASSERT_OK_AND_ASSIGN(InodeId b, MakeDir(kRootInode, "b", 21));
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  ASSERT_OK_AND_ASSIGN(UpsertResult g, Make(31));
  ASSERT_THAT(LinkDentry(ctx_, a, "f", f.id), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, b, "g", g.id), IsOk());

  ASSERT_THAT(SetNegative(ctx_, a, "f"), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, b, "g", f.id), IsOk());
  EXPECT_THAT(CachedLookup(ctx_, b, "g"), IsOkAndHolds(IsFoundAs(f.id)));
  // The replaced inode's row survives (it may have other links).
  EXPECT_THAT(GetAttr(ctx_, g.id), IsOk());

  // A directory's parent follows its dentry.
  ASSERT_THAT(SetNegative(ctx_, kRootInode, "b"), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, a, "b", b), IsOk());
  EXPECT_THAT(CachedParentOf(ctx_, b), IsOkAndHolds(Optional(a)));
}

TEST_F(MetadataCacheTest, ForgetNegativeDentriesKeepsPositiveOnes) {
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", 20));
  ASSERT_OK_AND_ASSIGN(UpsertResult file, Make(30));
  ASSERT_THAT(LinkDentry(ctx_, dir, "f", file.id), IsOk());
  ASSERT_THAT(SetNegative(ctx_, dir, "ghost"), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, dir, true), IsOk());

  ASSERT_THAT(ForgetNegativeDentries(ctx_, dir), IsOk());
  EXPECT_THAT(CachedLookup(ctx_, dir, "ghost"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
  EXPECT_THAT(CachedLookup(ctx_, dir, "f"), IsOkAndHolds(IsFoundAs(file.id)));
  EXPECT_THAT(IsDirComplete(ctx_, dir), IsOkAndHolds(false));
  EXPECT_THAT(ForgetNegativeDentries(ctx_, 999),
              StatusIs(absl::StatusCode::kNotFound));
}

// A reader's offset is a row's number, and a new row's is the highest plus one:
// a deleted highest row would give its number to the next name, which a reader
// that is past it would miss (formal/known_bugs/listing_forget_deletes).
TEST_F(MetadataCacheTest, AReaderMissesNoNameAfterNegativeOnesAreForgotten) {
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", 20));
  ASSERT_OK_AND_ASSIGN(UpsertResult file, Make(30));
  ASSERT_THAT(LinkDentry(ctx_, dir, "removed", file.id), IsOk());
  std::vector<int64_t> cursors = ListCursors(ctx_, dir);
  ASSERT_THAT(SetNegative(ctx_, dir, "removed"), IsOk());
  ASSERT_THAT(ForgetNegativeDentries(ctx_, dir), IsOk());

  // The relisting finds a name that the cache had not met.
  ASSERT_THAT(LinkDentry(ctx_, dir, "found", file.id), IsOk());
  EXPECT_THAT(ListNames(ctx_, dir, cursors.back()), ElementsAre("found"));
}

// An NFS client's reader goes on from its offset after a crash of dcfs, whose
// next start believes nothing of a directory that was being changed. The
// relisting finds the names in another order
// (formal/known_bugs/listing_recover_deletes). A listed name may be gone, too
// (formal/known_bugs/recovery_keeps_listed).
TEST_F(MetadataCacheTest, AReaderGetsEachNameOnceOverARecovery) {
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", 20));
  ASSERT_OK_AND_ASSIGN(UpsertResult file, Make(30));
  for (std::string_view name : {"a", "b", "c"}) {
    ASSERT_THAT(LinkDentry(ctx_, dir, name, file.id), IsOk());
  }
  ASSERT_THAT(SetListed(ctx_, dir, "listed", {.ino = 31}), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, dir, true), IsOk());
  std::vector<int64_t> cursors = ListCursors(ctx_, dir);
  ASSERT_THAT(cursors, ::testing::SizeIs(3));
  std::array<InodeId, 1> changed = {dir};
  ASSERT_THAT(MarkDirty(ctx_, changed), IsOk());

  ASSERT_THAT(RecoverDirty(ctx_), IsOkAndHolds(1));
  EXPECT_THAT(IsDirComplete(ctx_, dir), IsOkAndHolds(false));
  EXPECT_THAT(CountRows(db_, "dentries WHERE d_ino IS NOT NULL"),
              IsOkAndHolds(0));
  for (std::string_view name : {"c", "a", "b"}) {
    EXPECT_THAT(CachedLookup(ctx_, dir, name),
                IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
    ASSERT_THAT(LinkDentry(ctx_, dir, name, file.id), IsOk());
  }
  EXPECT_THAT(ListNames(ctx_, dir, cursors[1]), ElementsAre("c"));
}

TEST_F(MetadataCacheTest, RecycledBackingInodeGetsNewRow) {
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", 20));
  ASSERT_OK_AND_ASSIGN(UpsertResult old, Make(30, S_IFREG, 1));
  ASSERT_THAT(LinkDentry(ctx_, dir, "f", old.id), IsOk());
  ASSERT_THAT(CachedSetXattr(ctx_, old.id, "user.k", "v"), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, dir, true), IsOk());

  ASSERT_OK_AND_ASSIGN(UpsertResult fresh, Make(30, S_IFREG, 2));
  EXPECT_TRUE(fresh.created);
  EXPECT_NE(fresh.id, old.id);
  EXPECT_NE(fresh.fuse_gen, old.fuse_gen);
  EXPECT_THAT(GetAttr(ctx_, old.id), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(CachedLookup(ctx_, dir, "f"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
  EXPECT_THAT(IsDirComplete(ctx_, dir), IsOkAndHolds(false));
  EXPECT_THAT(CountRows(db_, "xattrs"), IsOkAndHolds(0));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, fresh.id));
  EXPECT_EQ(attr.backing_gen, 2u);
  EXPECT_EQ(attr.backing_ino, 30u);
}

TEST_F(MetadataCacheTest, MarkUnknownIsPhaseOne) {
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  ASSERT_OK_AND_ASSIGN(UpsertResult g, Make(31));
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "f", f.id), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "g", g.id), IsOk());
  ASSERT_THAT(SetNegative(ctx_, kRootInode, "n"), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "stays", g.id), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, true), IsOk());

  std::vector<std::string> names = {"f", "g", "n", "absent"};
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, names), IsOk());
  for (const std::string &name : names) {
    EXPECT_THAT(CachedLookup(ctx_, kRootInode, name),
                IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)))
        << name;
  }
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "stays"),
              IsOkAndHolds(IsFoundAs(g.id)));
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(false));
  EXPECT_THAT(GetAttr(ctx_, f.id), IsOk());
  EXPECT_THAT(GetAttr(ctx_, g.id), IsOk());
}

TEST_F(MetadataCacheTest, IsDirComplete) {
  ASSERT_OK_AND_ASSIGN(UpsertResult d, Make(20, S_IFDIR));
  // No directories row yet: incomplete.
  EXPECT_THAT(IsDirComplete(ctx_, d.id), IsOkAndHolds(false));
  ASSERT_THAT(MarkDirComplete(ctx_, d.id, true), IsOk());
  EXPECT_THAT(IsDirComplete(ctx_, d.id), IsOkAndHolds(true));
  ASSERT_THAT(MarkDirComplete(ctx_, d.id, false), IsOk());
  EXPECT_THAT(IsDirComplete(ctx_, d.id), IsOkAndHolds(false));
  EXPECT_THAT(MarkDirComplete(ctx_, 999, true),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(MetadataCacheTest, ListDirPagesWithCursor) {
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "one", f.id), IsOk());
  ASSERT_THAT(SetNegative(ctx_, kRootInode, "negative"), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "two", f.id), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "three", f.id), IsOk());

  std::vector<std::string> seen;
  int64_t cursor = 0;
  // More than the three entries: a listing that does not end fails.
  constexpr int kEnoughPages = 5;
  for (int page = 0; page < kEnoughPages; ++page) {
    int calls = 0;
    ASSERT_THAT(ListDir(ctx_, kRootInode, cursor,
                        [&](std::string_view name, InodeId child,
                            int64_t next) -> absl::StatusOr<bool> {
                          ++calls;
                          EXPECT_EQ(child, f.id);
                          seen.emplace_back(name);
                          cursor = next;
                          return false;  // page size 1
                        }),
                IsOk());
    if (calls == 0) break;
  }
  EXPECT_THAT(seen, ElementsAre("one", "two", "three"));

  // Replacing an entry in place keeps its position.
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "one", f.id), IsOk());
  EXPECT_THAT(ListNames(ctx_, kRootInode), ElementsAre("one", "two", "three"));

  // Callback errors propagate.
  EXPECT_THAT(
      ListDir(ctx_, kRootInode, 0,
              [](std::string_view, InodeId, int64_t) -> absl::StatusOr<bool> {
                return absl::AbortedError("stop");
              }),
      StatusIs(absl::StatusCode::kAborted));
}

TEST_F(MetadataCacheTest, ListDirSpansBatchesAndAllowsWritesInCallback) {
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  constexpr int kEntries = 150;  // more than one internal batch
  for (int i = 0; i < kEntries; ++i) {
    ASSERT_THAT(LinkDentry(ctx_, kRootInode, absl::StrCat("e", i), f.id),
                IsOk());
  }
  int count = 0;
  ASSERT_THAT(
      ListDir(
          ctx_, kRootInode, 0,
          [&](std::string_view name, InodeId, int64_t) -> absl::StatusOr<bool> {
            EXPECT_EQ(name, absl::StrCat("e", count));
            ++count;
            // Reads and writes from inside the callback.
            RETURN_IF_ERROR(CachedLookup(ctx_, kRootInode, name).status());
            RETURN_IF_ERROR(
                SetNegative(ctx_, kRootInode, absl::StrCat("neg", count)));
            return true;
          }),
      IsOk());
  EXPECT_EQ(count, kEntries);
}

// A listing that the cache cannot read is an error, and not one of no names. No
// proof, and none tried: it is SQLite that fails.
TEST_F(MetadataCacheTest, AListingThatCannotBeReadIsAnError) {
  ASSERT_THAT(db_.Exec("DROP TABLE subvolumes"), IsOk());
  EXPECT_THAT(ListDir(ctx_, kRootInode, 0,
                      [](std::string_view, InodeId,
                         int64_t) -> absl::StatusOr<bool> { return true; })
                  .ToString(),
              HasSubstr("subvolumes"));
}

// Phase 6.2: a readdir reply is built from ListDir pages, so one page's cost
// must depend on the page, not on the directory's size: with no index
// serving "parent = ? AND rowid > ? ORDER BY rowid", every page scanned and
// sorted the whole directory, and listing n entries took O(n^2) (a cached
// 10000-entry listing took 3.5 s, 27x the backing filesystem's).
TEST_F(MetadataCacheTest, ListDirPageCostDoesNotGrowWithTheDirectory) {
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  ASSERT_OK_AND_ASSIGN(InodeId small, MakeDir(kRootInode, "small", 31));
  ASSERT_OK_AND_ASSIGN(InodeId big, MakeDir(kRootInode, "big", 32));
  constexpr int kSmall = 100;
  constexpr int kBig = 5000;
  ASSERT_THAT(FillDirectory(small, kSmall, f.id), IsOk());
  ASSERT_THAT(FillDirectory(big, kBig, f.id), IsOk());

  // One page (ListDir reads 64 rows per query), from the start and from
  // near the end, stopping after the first entry delivered.
  auto first_page_cost = [&](InodeId dir, int64_t cursor) {
    return CountVmInstructions(db_, [&] {
      EXPECT_THAT(
          ListDir(ctx_, dir, cursor,
                  [](std::string_view, InodeId,
                     int64_t) -> absl::StatusOr<bool> { return false; }),
          IsOk());
    });
  };
  int64_t small_cost = first_page_cost(small, 0);
  ASSERT_GT(small_cost, 0);
  EXPECT_LE(first_page_cost(big, 0), 2 * small_cost);

  int64_t last_cursor = 0;
  ASSERT_THAT(ListDir(ctx_, big, 0,
                      [&](std::string_view, InodeId,
                          int64_t next) -> absl::StatusOr<bool> {
                        last_cursor = next;
                        return true;
                      }),
              IsOk());
  ASSERT_GT(last_cursor, kBig);  // rowids: the directory rows came first
  // A page from the middle of the big directory (cursor of its 2500th
  // entry) is still one page's work.
  int64_t middle = 0;
  int n = 0;
  ASSERT_THAT(ListDir(ctx_, big, 0,
                      [&](std::string_view, InodeId,
                          int64_t next) -> absl::StatusOr<bool> {
                        middle = next;
                        return ++n < kBig / 2;
                      }),
              IsOk());
  EXPECT_LE(first_page_cost(big, middle), 2 * small_cost);
}

// The completeness check every readdir request starts with ("no name of this
// directory is unknown") likewise looked at every entry of the directory.
TEST_F(MetadataCacheTest, IsDirCompleteCostDoesNotGrowWithTheDirectory) {
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  ASSERT_OK_AND_ASSIGN(InodeId small, MakeDir(kRootInode, "small", 31));
  ASSERT_OK_AND_ASSIGN(InodeId big, MakeDir(kRootInode, "big", 32));
  constexpr int kSmall = 100;
  constexpr int kBig = 5000;
  ASSERT_THAT(FillDirectory(small, kSmall, f.id), IsOk());
  ASSERT_THAT(FillDirectory(big, kBig, f.id), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, small, true), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, big, true), IsOk());

  auto cost = [&](InodeId dir) {
    return CountVmInstructions(db_, [&] {
      EXPECT_THAT(IsDirComplete(ctx_, dir), IsOkAndHolds(true));
    });
  };
  int64_t small_cost = cost(small);
  ASSERT_GT(small_cost, 0);
  EXPECT_LE(cost(big), 2 * small_cost);

  // And it still notices an unknown name.
  ASSERT_THAT(MarkUnknown(ctx_, big, std::vector<std::string>{"e4000"}),
              IsOk());
  EXPECT_THAT(IsDirComplete(ctx_, big), IsOkAndHolds(false));
  ASSERT_THAT(LinkDentry(ctx_, big, "e4000", f.id), IsOk());
  EXPECT_THAT(IsDirComplete(ctx_, big), IsOkAndHolds(true));
}

// A listing shows present names and stubs (refused names, step 23.5), in
// first-linked order, and a name that goes unknown and comes back keeps
// its position (its offset), so a cursor taken before the change still
// resumes in the right place.
TEST_F(MetadataCacheTest, ListDirOrderSurvivesStateChanges) {
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  for (std::string_view name : {"a", "b", "c", "d", "e"}) {
    ASSERT_THAT(LinkDentry(ctx_, kRootInode, name, f.id), IsOk());
  }
  int64_t after_b = 0;
  int n = 0;
  ASSERT_THAT(ListDir(ctx_, kRootInode, 0,
                      [&](std::string_view, InodeId,
                          int64_t next) -> absl::StatusOr<bool> {
                        after_b = next;
                        return ++n < 2;
                      }),
              IsOk());
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, std::vector<std::string>{"c"}),
              IsOk());
  ASSERT_THAT(SetNegative(ctx_, kRootInode, "d"), IsOk());
  ASSERT_OK_AND_ASSIGN(
      InodeId stub,
      SetRefused(ctx_, kRootInode, "e", Stx(31, S_IFDIR | 0755), Sub(303)));
  EXPECT_TRUE(IsStub(stub));
  EXPECT_THAT(ListNames(ctx_, kRootInode), ElementsAre("a", "b", "e"));
  std::vector<std::string> rest;
  std::vector<InodeId> rest_ids;
  ASSERT_THAT(ListDir(ctx_, kRootInode, after_b,
                      [&](std::string_view name, InodeId child,
                          int64_t) -> absl::StatusOr<bool> {
                        rest.emplace_back(name);
                        rest_ids.push_back(child);
                        return true;
                      }),
              IsOk());
  EXPECT_THAT(rest, ElementsAre("e"));
  EXPECT_THAT(rest_ids, ElementsAre(stub));
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "e", f.id), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "c", f.id), IsOk());
  EXPECT_THAT(ListNames(ctx_, kRootInode), ElementsAre("a", "b", "c", "e"));
  rest.clear();
  ASSERT_THAT(ListDir(ctx_, kRootInode, after_b,
                      [&](std::string_view name, InodeId,
                          int64_t) -> absl::StatusOr<bool> {
                        rest.emplace_back(name);
                        return true;
                      }),
              IsOk());
  EXPECT_THAT(rest, ElementsAre("c", "e"));
}

// A statx whose backing reported no birth time: the bit is clear and the
// field holds a dummy.
struct statx WithoutBtime(struct statx stx) {
  stx.stx_mask &= ~static_cast<uint32_t>(STATX_BTIME);
  stx.stx_btime = {.tv_sec = 0, .tv_nsec = 0, .__reserved = 0};
  return stx;
}

// A poisoned reply (btime design note, section 0): the bit is clear and the
// field holds a nonzero dummy, as statx(2) allows (man-pages 6.7, statx: a
// filesystem that does not support a field "will fill in a dummy value ...
// if one is available"). chosen: a value no real birth time holds (the test
// files are created at run time), so a stored dummy never reads as
// reported.
constexpr int64_t kDummyBtimeSeconds = 1;
constexpr uint32_t kDummyBtimeNanoseconds = 2;

struct statx PoisonBtime(struct statx stx) {
  stx.stx_mask &= ~static_cast<uint32_t>(STATX_BTIME);
  stx.stx_btime = {.tv_sec = kDummyBtimeSeconds,
                   .tv_nsec = kDummyBtimeNanoseconds,
                   .__reserved = 0};
  return stx;
}

// The btime columns Stx stores for `ino`, as a WHERE fragment for CountRows.
std::string StxBtimeColumns(uint64_t ino) {
  struct statx stx = Stx(ino, S_IFREG);
  return absl::StrCat("btime_s = ", stx.stx_btime.tv_sec,
                      " AND btime_ns = ", stx.stx_btime.tv_nsec);
}

// Birth-time design note T17: a birth time the backing did not report is
// stored as NULL, not as 0,0.
TEST_F(MetadataCacheTest, UpsertStoresNullForAnUnreportedBirthTime) {
  ASSERT_OK_AND_ASSIGN(UpsertResult row,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h40"),
                                   WithoutBtime(Stx(40, S_IFREG)), 0,
                                   StatOnDisk::kNotKnownToDiffer));
  EXPECT_THAT(
      CountRows(db_, absl::StrCat("inodes WHERE id = ", row.id,
                                  " AND btime_s IS NULL AND btime_ns IS NULL")),
      IsOkAndHolds(1));
}

// T14: the same for a stub, whose columns allow NULL.
TEST_F(MetadataCacheTest, SetRefusedStoresNullForAnUnknownBirthTime) {
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", 41));
  ASSERT_OK_AND_ASSIGN(
      InodeId mp, SetRefused(ctx_, dir, "mp",
                             WithoutBtime(Stx(2, S_IFDIR | 0755)), Sub(300)));
  EXPECT_THAT(
      CountRows(db_, absl::StrCat("subvolumes WHERE id = ", mp,
                                  " AND btime_s IS NULL AND btime_ns IS NULL")),
      IsOkAndHolds(1));
}

// A boundary root whose statx reports a time that is no time: an existing
// stub keeps the times it holds, its other attributes are rewritten, and a
// new stub holds the epoch (its columns cannot be NULL): russ, 2026-12-01,
// option (a) of row F1357.
TEST_F(MetadataCacheTest, AStubKeepsItsTimesOverARootsNotATime) {
  constexpr uint64_t kDirIno = 44;
  constexpr mode_t kBefore = 0755;
  constexpr mode_t kAfter = 0700;
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", kDirIno));
  ASSERT_OK_AND_ASSIGN(
      InodeId mp,
      SetRefused(ctx_, dir, "mp", Stx(2, S_IFDIR | kBefore), Sub(300)));
  struct statx bad = Stx(2, S_IFDIR | kAfter);
  bad.stx_mtime.tv_nsec = kNanosPerSecond;
  bad.stx_atime = {.tv_sec = 1, .tv_nsec = 1, .__reserved = 0};
  ASSERT_THAT(SetRefused(ctx_, dir, "mp", bad, Sub(300)), IsOkAndHolds(mp));
  ASSERT_OK_AND_ASSIGN(SubvolumeRow kept, GetSubvolume(ctx_, mp));
  EXPECT_THAT(
      kept.attr.times,
      Optional(AllOf(Field(&StatxTimeSet::mtime,
                           TimeAt(kStxMtimeSeconds, kStxMtimeNanoseconds)),
                     Field(&StatxTimeSet::atime,
                           TimeAt(kStxAtimeSeconds, kStxAtimeNanoseconds)))));
  EXPECT_EQ(kept.attr.st.st_mode, S_IFDIR | kAfter) << "the rest is rewritten";

  ASSERT_OK_AND_ASSIGN(InodeId fresh,
                       SetRefused(ctx_, dir, "mp2", bad, Sub(302)));
  ASSERT_OK_AND_ASSIGN(SubvolumeRow epoch, GetSubvolume(ctx_, fresh));
  EXPECT_THAT(epoch.attr.times,
              Optional(AllOf(Field(&StatxTimeSet::mtime, absl::UnixEpoch()),
                             Field(&StatxTimeSet::atime, absl::UnixEpoch()))));

  // Another subvolume at the name: the times were not its own to keep.
  ASSERT_OK_AND_ASSIGN(InodeId other,
                       SetRefused(ctx_, dir, "mp", bad, Sub(304)));
  ASSERT_OK_AND_ASSIGN(SubvolumeRow replaced, GetSubvolume(ctx_, other));
  EXPECT_THAT(replaced.attr.times,
              Optional(Field(&StatxTimeSet::mtime, absl::UnixEpoch())));
}

// An inode row inserted from a statx whose time is no time holds no times:
// its time columns are NULL, not the epoch, so no reply can take a stand-in
// for one (CachedAttr::times is empty).
TEST_F(MetadataCacheTest, AnInsertFromANotATimeStoresNoTimes) {
  constexpr uint64_t kIno = 45;
  struct statx bad = Stx(kIno, S_IFREG);
  bad.stx_mtime.tv_nsec = kNanosPerSecond;
  ASSERT_OK_AND_ASSIGN(UpsertResult row,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h45"), bad, 0,
                                   StatOnDisk::kNotKnownToDiffer));
  EXPECT_THAT(CountRows(db_, absl::StrCat("inodes WHERE id = ", row.id,
                                          " AND atime_s IS NULL AND mtime_s "
                                          "IS NULL AND ctime_s IS NULL")),
              IsOkAndHolds(1));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, row.id));
  EXPECT_FALSE(attr.valid);
  EXPECT_THAT(attr.times, Eq(std::nullopt));
  ASSERT_THAT(UpdateAttr(ctx_, row.id, Stx(kIno, S_IFREG)), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr filled, GetAttr(ctx_, row.id));
  EXPECT_THAT(filled.times,
              Optional(Field(&StatxTimeSet::mtime,
                             TimeAt(kStxMtimeSeconds, kStxMtimeNanoseconds))));
}

// WithStatx over a row that holds no times, with a statx whose times are
// times: the reply holds the statx's times, and says it holds times.
TEST_F(MetadataCacheTest, WithStatxOverARowWithNoTimesHoldsTheStatxsTimes) {
  constexpr uint64_t kIno = 46;
  struct statx bad = Stx(kIno, S_IFREG);
  bad.stx_mtime.tv_nsec = kNanosPerSecond;
  ASSERT_OK_AND_ASSIGN(UpsertResult row,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h46"), bad, 0,
                                   StatOnDisk::kNotKnownToDiffer));
  ASSERT_OK_AND_ASSIGN(CachedAttr none, GetAttr(ctx_, row.id));
  ASSERT_THAT(none.times, Eq(std::nullopt));
  ReplyAttr reply = WithStatx(none, Stx(kIno, S_IFREG));
  EXPECT_THAT(reply.raw_times, Eq(std::nullopt));
  EXPECT_THAT(reply.attr.times,
              Optional(Field(&StatxTimeSet::mtime,
                             TimeAt(kStxMtimeSeconds, kStxMtimeNanoseconds))));
}

// A directory row that holds no times (inserted from a statx whose times
// were not times) still holds none after DropAtimeStamp: it writes no
// access time beside NULL modification and change times.
TEST_F(MetadataCacheTest, DropAtimeStampWritesNoTimeIntoARowWithNone) {
  constexpr uint64_t kIno = 47;
  struct statx bad = Stx(kIno, S_IFDIR | S_IRWXU);
  bad.stx_mtime.tv_nsec = kNanosPerSecond;
  ASSERT_OK_AND_ASSIGN(UpsertResult row,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h47"), bad, 0,
                                   StatOnDisk::kNotKnownToDiffer));
  ASSERT_THAT(DropAtimeStamp(ctx_, row.id), IsOk());
  EXPECT_THAT(CountRows(db_, absl::StrCat("inodes WHERE id = ", row.id,
                                          " AND atime_s IS NULL AND atime_ns "
                                          "IS NULL")),
              IsOkAndHolds(1));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, row.id));
  EXPECT_THAT(attr.times, Eq(std::nullopt));
}

// FormatRawTimes writes each time's nanoseconds as nine digits at least, so
// that 1.000000005 does not read as 1.5; a nanosecond field of a second or
// more is written whole.
TEST_F(MetadataCacheTest, FormatRawTimesPadsTheNanoseconds) {
  constexpr uint32_t kFiveNanoseconds = 5;
  constexpr int64_t kCtimeSeconds = 3;
  EXPECT_EQ(FormatRawTimes(
                RawTimes{.atime = {.tv_sec = 1, .tv_nsec = kFiveNanoseconds},
                         .mtime = {.tv_sec = 2, .tv_nsec = kNanosPerSecond},
                         .ctime = {.tv_sec = kCtimeSeconds, .tv_nsec = 0}}),
            "atime 1.000000005, mtime 2.1000000000, ctime 3.000000000");
}

// A birth time of 0 seconds and some nanoseconds is a reported one: it is
// stored as it is, and not as NULL.
TEST_F(MetadataCacheTest, UpsertKeepsABirthTimeWithZeroSeconds) {
  constexpr uint64_t kZeroSecondsIno = 43;
  constexpr uint32_t kNanoseconds = 5;
  struct statx stx = Stx(kZeroSecondsIno, S_IFREG);
  stx.stx_btime = {.tv_sec = 0, .tv_nsec = kNanoseconds, .__reserved = 0};
  ASSERT_OK_AND_ASSIGN(UpsertResult row,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h43"), stx, 0,
                                   StatOnDisk::kNotKnownToDiffer));
  EXPECT_THAT(CountRows(db_, absl::StrCat("inodes WHERE id = ", row.id,
                                          " AND btime_s = 0 AND btime_ns = ",
                                          kNanoseconds)),
              IsOkAndHolds(1));
}

// The stored format is unchanged by the in-memory type: seconds and
// nanoseconds in the two columns, read back as the same absl::Time at the
// ends of the int64 range too.
TEST_F(MetadataCacheTest, AStoredBirthTimeAtAnInt64EndReadsBackExactly) {
  constexpr uint64_t kEndIno = 48;
  constexpr uint64_t kStartIno = 49;
  struct statx last = Stx(kEndIno, S_IFREG);
  last.stx_btime = {
      .tv_sec = INT64_MAX, .tv_nsec = kNanosPerSecond - 1, .__reserved = 0};
  ASSERT_OK_AND_ASSIGN(UpsertResult end,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h48"), last,
                                   0, StatOnDisk::kNotKnownToDiffer));
  EXPECT_THAT(
      CountRows(db_, absl::StrCat("inodes WHERE id = ", end.id,
                                  " AND btime_s = ", INT64_MAX,
                                  " AND btime_ns = ", kNanosPerSecond - 1)),
      IsOkAndHolds(1));
  ASSERT_OK_AND_ASSIGN(CachedAttr end_attr, GetAttr(ctx_, end.id));
  EXPECT_THAT(end_attr.btime,
              Optional(Eq(TimeAt(INT64_MAX, kNanosPerSecond - 1))));
  struct statx first = Stx(kStartIno, S_IFREG);
  first.stx_btime = {.tv_sec = INT64_MIN, .tv_nsec = 0, .__reserved = 0};
  ASSERT_OK_AND_ASSIGN(UpsertResult start,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h49"), first,
                                   0, StatOnDisk::kNotKnownToDiffer));
  ASSERT_OK_AND_ASSIGN(CachedAttr start_attr, GetAttr(ctx_, start.id));
  EXPECT_THAT(start_attr.btime, Optional(Eq(TimeAt(INT64_MIN, 0))));
}

// A row whose nanoseconds are out of range (an earlier build bound the
// statx field unchecked) is refused where it is read, by GetAttr and by the
// identity search of UpsertInode, and not read as an unknown birth time,
// which would agree with any object.
TEST_F(MetadataCacheTest, AStoredNanosecondOfASecondOrMoreIsRefused) {
  constexpr uint64_t kBadIno = 50;
  ASSERT_OK_AND_ASSIGN(
      UpsertResult row,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h50"), Stx(kBadIno, S_IFREG),
                  0, StatOnDisk::kNotKnownToDiffer));
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET btime_ns = ",
                                    kNanosPerSecond, " WHERE id = ", row.id)),
              IsOk());
  EXPECT_THAT(GetAttr(ctx_, row.id),
              StatusIs(absl::StatusCode::kInvalidArgument));
  EXPECT_THAT(
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h50"), Stx(kBadIno, S_IFREG),
                  0, StatOnDisk::kNotKnownToDiffer),
      StatusIs(absl::StatusCode::kInvalidArgument));
}

// The same for a stub row, which GetSubvolume reads with its own column list.
TEST_F(MetadataCacheTest, AStubWithAStoredNanosecondOfASecondOrMoreIsRefused) {
  constexpr uint64_t kBadStubIno = 51;
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", kBadStubIno));
  ASSERT_OK_AND_ASSIGN(
      InodeId mp,
      SetRefused(ctx_, dir, "mp", Stx(2, S_IFDIR | 0755), Sub(300)));
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE subvolumes SET btime_ns = ",
                                    kNanosPerSecond, " WHERE id = ", mp)),
              IsOk());
  EXPECT_THAT(GetSubvolume(ctx_, mp),
              StatusIs(absl::StatusCode::kInvalidArgument));
}

// The stub directory's and the plain file's modes, and the inode number,
// the tests below build their rows with.
constexpr mode_t kStubDirMode = S_IFDIR | 0755;
constexpr mode_t kPlainFileMode = S_IFREG | 0600;
constexpr ino_t kStatOfIno = 41;

// A row whose access, modification or change time is no time (a nanosecond
// field of a second or more) is corrupt: GetAttr refuses it with the
// database's corrupt status, which reaches the kernel as EIO, and never as
// a time. A birth time's is refused as an invalid argument instead (the
// test above).
TEST_F(MetadataCacheTest, AStoredTimeOfASecondOrMoreIsACorruptRow) {
  constexpr uint64_t kBadIno = 52;
  ASSERT_OK_AND_ASSIGN(
      UpsertResult row,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h52"), Stx(kBadIno, S_IFREG),
                  0, StatOnDisk::kNotKnownToDiffer));
  for (std::string_view column : {"atime_ns", "mtime_ns", "ctime_ns"}) {
    ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET ", column, " = ",
                                      kNanosPerSecond, " WHERE id = ", row.id)),
                IsOk());
    absl::StatusOr<CachedAttr> attr = GetAttr(ctx_, row.id);
    // The whole status that refused the time, in the corrupt one's message.
    EXPECT_THAT(attr.status(),
                StatusIs(absl::StatusCode::kInternal,
                         HasSubstr(absl::StrCat("INVALID_ARGUMENT: tv_nsec ",
                                                kNanosPerSecond, " is not"))));
    EXPECT_THAT(sqlite3::GetSqliteCodeFromStatus(attr.status()),
                IsOkAndHolds(SQLITE_CORRUPT));
    ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET ", column,
                                      " = 0 WHERE id = ", row.id)),
                IsOk());
  }
  EXPECT_THAT(GetAttr(ctx_, row.id), IsOk());
}

// The same for a stub row, which GetSubvolume reads with its own column list.
TEST_F(MetadataCacheTest, AStubWithAStoredTimeOfASecondOrMoreIsACorruptRow) {
  constexpr uint64_t kBadStubIno = 53;
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", kBadStubIno));
  ASSERT_OK_AND_ASSIGN(
      InodeId mp, SetRefused(ctx_, dir, "mp", Stx(2, kStubDirMode), Sub(300)));
  for (std::string_view column : {"atime_ns", "mtime_ns", "ctime_ns"}) {
    ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE subvolumes SET ", column, " = ",
                                      kNanosPerSecond, " WHERE id = ", mp)),
                IsOk());
    absl::StatusOr<SubvolumeRow> stub = GetSubvolume(ctx_, mp);
    EXPECT_THAT(stub.status(), StatusIs(absl::StatusCode::kInternal));
    EXPECT_THAT(sqlite3::GetSqliteCodeFromStatus(stub.status()),
                IsOkAndHolds(SQLITE_CORRUPT));
    ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE subvolumes SET ", column,
                                      " = 0 WHERE id = ", mp)),
                IsOk());
  }
  EXPECT_THAT(GetSubvolume(ctx_, mp), IsOk());
}

// The columns dcfs reads into 32 unsigned bits, but `fuse_gen`: BindAttrs
// binds each from a __u16 or __u32 of a statx (include/uapi/linux/stat.h).
constexpr std::array<std::string_view, 5> kNarrowAttrColumns = {
    "mode", "nlink", "uid", "gid", "blksize"};

// 2^32 + 1000, which reads as 1000 if its high bits are cut.
constexpr int64_t kWiderThan32Bits = (int64_t{1} << 32) + 1000;

// The largest user id a file can have: 2^32 - 1 is no id
// (include/linux/uidgid.h:uid_valid, Linux v6.18).
constexpr int64_t kLargestUid = 4294967294;

// A row whose stored value does not fit the field it is read into (a corrupt
// or foreign row) is refused as one with a malformed device is, naming the
// column, and never as the value its low bits make.
TEST_F(MetadataCacheTest, AStoredAttributeOutOfRangeIsRefused) {
  constexpr uint64_t kBadIno = 62;
  ASSERT_OK_AND_ASSIGN(UpsertResult row, Make(kBadIno));
  auto plant = [&](std::string_view column, int64_t value) {
    ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET ", column, " = ",
                                      value, " WHERE id = ", row.id)),
                IsOk());
  };
  for (int64_t bad : {kWiderThan32Bits, int64_t{-1}}) {
    for (std::string_view column : kNarrowAttrColumns) {
      plant(column, bad);
      EXPECT_THAT(
          GetAttr(ctx_, row.id),
          StatusIs(absl::StatusCode::kInvalidArgument,
                   HasSubstr(absl::StrCat("column ", column, ": ", bad))));
      plant(column, 0);
    }
    plant("fuse_gen", bad);
    EXPECT_THAT(GetAttr(ctx_, row.id),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr(absl::StrCat("column fuse_gen: ", bad))));
    EXPECT_THAT(GetGeneration(ctx_, row.id),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr(absl::StrCat("column fuse_gen: ", bad))));
    plant("fuse_gen", 1);
  }
  EXPECT_THAT(GetAttr(ctx_, row.id), IsOk());
}

// A stored flag is 0 or 1: one that is neither is no "yes", but a value out of
// range, whatever reads it.
TEST_F(MetadataCacheTest, AStoredFlagThatIsNeither0Nor1IsRefused) {
  constexpr uint64_t kDirIno = 68;
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", kDirIno));
  auto set = [&](std::string_view table, std::string_view assignment,
                 std::string_view key) {
    ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE ", table, " SET ", assignment,
                                      " WHERE ", key, " = ", dir)),
                IsOk());
  };
  auto refused = [](std::string_view column) {
    return StatusIs(absl::StatusCode::kInvalidArgument,
                    HasSubstr(absl::StrCat("column ", column, ": 2 ")));
  };
  auto ignore = [](std::string_view, InodeId, int64_t) { return true; };

  set("inodes", "attrs_valid = 2", "id");
  EXPECT_THAT(GetAttr(ctx_, dir), refused("attrs_valid"));
  EXPECT_THAT(ListDir(ctx_, kRootInode, 0, ignore), refused("attrs_valid"));
  EXPECT_THAT(Touch(ctx_, dir,
                    timespec{.tv_sec = kStxCtimeSeconds, .tv_nsec = 0}, Stamps),
              refused("attrs_valid"));
  set("inodes", "attrs_valid = 1, xattrs_complete = 2", "id");
  EXPECT_THAT(GetAttr(ctx_, dir), IsOk());
  EXPECT_THAT(ListXattrs(ctx_, dir), refused("xattrs_complete"));

  set("directories", "children_complete = 2", "inode");
  EXPECT_THAT(IsDirComplete(ctx_, dir), refused("children_complete"));
  EXPECT_THAT(CachedLookup(ctx_, dir, "no such name"),
              refused("children_complete"));
}

// A start after a crash forgets the completeness of a dirty directory, so a
// damaged flag of one does not keep the start from it: the directory is only
// not listed again. A damaged reason, which would leave the row out of the
// recovery, stops it.
TEST_F(MetadataCacheTest, RecoveryForgetsADamagedCompleteness) {
  constexpr uint64_t kDirIno = 69;
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", kDirIno));
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE directories SET "
                                    "children_complete = 2 WHERE inode = ",
                                    dir)),
              IsOk());
  ASSERT_THAT(db_.Exec(absl::StrCat("INSERT INTO dirty (inode, seq) VALUES (",
                                    dir, ", 1)")),
              IsOk());
  ASSERT_OK_AND_ASSIGN(RowsToRecover rows, ListRowsToRecover(ctx_));
  EXPECT_THAT(rows.mutated, ElementsAre(dir));
  EXPECT_THAT(rows.listed, IsEmpty());
  ASSERT_THAT(RecoverDirty(ctx_, /*dead_open=*/false), IsOk());
  EXPECT_THAT(IsDirComplete(ctx_, dir), IsOkAndHolds(false));

  ASSERT_THAT(db_.ExecScript("PRAGMA ignore_check_constraints = ON; "
                             "UPDATE dirty SET reason = 'bogus'"),
              IsOk());
  EXPECT_THAT(
      ListRowsToRecover(ctx_),
      StatusIs(absl::StatusCode::kInvalidArgument, HasSubstr("reason: 2")));
}

// A hold of no kind is refused: a written one taken for an open's would be
// read as current, and the other way round forgotten for nothing.
TEST_F(MetadataCacheTest, AHoldOfNoKindIsRefused) {
  ASSERT_OK_AND_ASSIGN(UpsertResult r, Make(74));
  ASSERT_THAT(MarkWrittenHeld(ctx_, r.id), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<HeldRow> held, ListHeld(ctx_));
  ASSERT_EQ(held.size(), 1u);
  EXPECT_TRUE(held[0].written);
  ASSERT_THAT(db_.ExecScript("PRAGMA ignore_check_constraints = ON; "
                             "UPDATE held_inodes SET written = 2"),
              IsOk());
  EXPECT_THAT(ListHeld(ctx_), StatusIs(absl::StatusCode::kInvalidArgument,
                                       HasSubstr("written: 2")));
}

// The same for a stub row, which GetSubvolume reads with its own column list
// (schema.sql refuses a negative fuse_gen there).
TEST_F(MetadataCacheTest, AStubWithAStoredAttributeOutOfRangeIsRefused) {
  constexpr uint64_t kBadStubIno = 63;
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", kBadStubIno));
  ASSERT_OK_AND_ASSIGN(
      InodeId mp, SetRefused(ctx_, dir, "mp", Stx(2, kStubDirMode), Sub(300)));
  auto plant = [&](std::string_view column, int64_t value) {
    ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE subvolumes SET ", column, " = ",
                                      value, " WHERE id = ", mp)),
                IsOk());
  };
  for (int64_t bad : {kWiderThan32Bits, int64_t{-1}}) {
    for (std::string_view column : kNarrowAttrColumns) {
      plant(column, bad);
      EXPECT_THAT(
          GetSubvolume(ctx_, mp),
          StatusIs(absl::StatusCode::kInvalidArgument,
                   HasSubstr(absl::StrCat("column ", column, ": ", bad))));
      plant(column, 0);
    }
  }
  plant("fuse_gen", kWiderThan32Bits);
  EXPECT_THAT(
      GetSubvolume(ctx_, mp),
      StatusIs(absl::StatusCode::kInvalidArgument,
               HasSubstr(absl::StrCat("column fuse_gen: ", kWiderThan32Bits))));
  plant("fuse_gen", 1);
  EXPECT_THAT(GetSubvolume(ctx_, mp), IsOk());
}

// The largest values the backing or dcfs itself can give each column read
// back whole: the check refuses none of them.
TEST_F(MetadataCacheTest, TheLargestStoredAttributesRead) {
  constexpr uint64_t kLargeIno = 64;
  struct statx stx = Stx(kLargeIno, S_IFREG);
  stx.stx_mode = UINT16_MAX;
  stx.stx_nlink = UINT32_MAX;
  stx.stx_uid = kLargestUid;
  stx.stx_gid = kLargestUid;
  stx.stx_blksize = UINT32_MAX;
  ASSERT_OK_AND_ASSIGN(UpsertResult row,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h64"), stx, 0,
                                   StatOnDisk::kNotKnownToDiffer));
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET fuse_gen = ", UINT32_MAX,
                                    " WHERE id = ", row.id)),
              IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, row.id));
  EXPECT_EQ(attr.fuse_gen, UINT32_MAX);
  EXPECT_EQ(attr.st.st_mode, UINT16_MAX);
  EXPECT_EQ(attr.st.st_nlink, UINT32_MAX);
  EXPECT_EQ(attr.st.st_uid, kLargestUid);
  EXPECT_EQ(attr.st.st_gid, kLargestUid);
  EXPECT_EQ(attr.st.st_blksize, UINT32_MAX);
  EXPECT_THAT(GetGeneration(ctx_, row.id), IsOkAndHolds(UINT32_MAX));
}

// An object found again under a row whose fuse_gen is out of range: the
// probe's upsert is refused, as one that meets a bad birth time is, and
// hands out no cut generation; the row stays as it was.
TEST_F(MetadataCacheTest, AnUpsertRefusesAMatchingRowsGenerationOutOfRange) {
  constexpr uint64_t kBadIno = 65;
  ASSERT_OK_AND_ASSIGN(UpsertResult row, Make(kBadIno));
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET fuse_gen = ",
                                    kWiderThan32Bits, " WHERE id = ", row.id)),
              IsOk());
  EXPECT_THAT(Make(kBadIno, kPlainFileMode),
              StatusIs(absl::StatusCode::kInvalidArgument,
                       HasSubstr("column fuse_gen")));
  EXPECT_THAT(
      CountRows(db_, absl::StrCat("inodes WHERE id = ", row.id,
                                  " AND fuse_gen = ", kWiderThan32Bits)),
      IsOkAndHolds(1));
  // The row is still the object's: a start that only asks which row it is
  // (mountpoints=) hands out no generation and is not refused.
  EXPECT_THAT(
      RowOfBackingObject(ctx_, Handle("h65"), 0, Stx(kBadIno, kPlainFileMode)),
      IsOkAndHolds(Optional(row.id)));
}

// A row whose handle type is out of range is another object's to an upsert, as
// one with any other type is, though its low bits are the probe's type: the
// row goes and the object gets a new one.
TEST_F(MetadataCacheTest, AnUpsertDoesNotMatchAHandleTypeOutOfRange) {
  constexpr uint64_t kBadIno = 67;
  ASSERT_OK_AND_ASSIGN(UpsertResult row, Make(kBadIno, kPlainFileMode));
  ASSERT_THAT(
      db_.Exec(absl::StrCat("UPDATE inodes SET handle_type = "
                            "handle_type + ",
                            int64_t{UINT32_MAX} + 1, " WHERE id = ", row.id)),
      IsOk());
  ASSERT_OK_AND_ASSIGN(UpsertResult fresh, Make(kBadIno, kPlainFileMode));
  EXPECT_TRUE(fresh.created);
  EXPECT_NE(fresh.id, row.id);
  EXPECT_THAT(GetAttr(ctx_, row.id), StatusIs(absl::StatusCode::kNotFound));
}

// A handle type is an int (struct file_handle): one out of its range is
// refused before anything opens the handle by it. A negative one is in
// range, and the kernel's to judge.
TEST_F(MetadataCacheTest, AStoredHandleTypeOutOfRangeIsRefused) {
  constexpr uint64_t kBadIno = 66;
  ASSERT_OK_AND_ASSIGN(UpsertResult row, Make(kBadIno));
  auto plant = [&](int64_t value) {
    ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE inodes SET handle_type = ", value,
                                      " WHERE id = ", row.id)),
                IsOk());
  };
  for (int64_t bad :
       {kWiderThan32Bits, int64_t{INT32_MAX} + 1, int64_t{INT32_MIN} - 1}) {
    plant(bad);
    EXPECT_THAT(GetAttrAndHandle(ctx_, row.id),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr(absl::StrCat("column handle_type: ", bad))));
    EXPECT_THAT(GetHandle(ctx_, row.id),
                StatusIs(absl::StatusCode::kInvalidArgument,
                         HasSubstr(absl::StrCat("column handle_type: ", bad))));
  }
  for (int good : {INT32_MIN, INT32_MAX}) {
    plant(good);
    ASSERT_OK_AND_ASSIGN(AttrAndHandle read, GetAttrAndHandle(ctx_, row.id));
    EXPECT_EQ(read.handle.handle_type, good);
  }
}

// The row's access, modification and change times, read back as absl::Time
// from the seconds and nanoseconds the columns hold (as the birth
// time is): the values Stx's statx carried, which UpsertInode stored.
TEST_F(MetadataCacheTest, GetAttrHoldsTheStoredTimes) {
  constexpr uint64_t kTimesIno = 54;
  ASSERT_OK_AND_ASSIGN(
      UpsertResult row,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h54"), Stx(kTimesIno, S_IFREG),
                  0, StatOnDisk::kNotKnownToDiffer));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, row.id));
  EXPECT_THAT(attr.times, Optional(TimesOf(Stx(kTimesIno, S_IFREG))));
}

// The same for a stub row, which GetSubvolume reads with its own column list.
TEST_F(MetadataCacheTest, GetSubvolumeHoldsTheStoredTimes) {
  constexpr uint64_t kTimesStubIno = 55;
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", kTimesStubIno));
  ASSERT_OK_AND_ASSIGN(
      InodeId mp, SetRefused(ctx_, dir, "mp", Stx(2, kStubDirMode), Sub(300)));
  ASSERT_OK_AND_ASSIGN(SubvolumeRow stub, GetSubvolume(ctx_, mp));
  EXPECT_THAT(stub.attr.times, Optional(TimesOf(Stx(2, kStubDirMode))));
}

// A statx whose access, modification or change time is no time (a
// nanosecond field of a second or more, which a file system can hold and
// the kernel copies into statx unchecked) is not recorded: the write
// succeeds, the row's attributes are left unknown, and no row holds a
// nanosecond field of a second or more.
TEST_F(MetadataCacheTest, AStatxTimeOfASecondOrMoreIsNotRecorded) {
  constexpr uint64_t kIno = 56;
  ASSERT_OK_AND_ASSIGN(
      UpsertResult row,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h56"), Stx(kIno, S_IFREG), 0,
                  StatOnDisk::kNotKnownToDiffer));
  for (auto field : {&statx::stx_atime, &statx::stx_mtime, &statx::stx_ctime}) {
    // Each field in turn, after a good statx made the row known.
    ASSERT_THAT(UpdateAttr(ctx_, row.id, Stx(kIno, S_IFREG)), IsOk());
    struct statx bad = Stx(kIno, S_IFREG);
    (bad.*field).tv_nsec = kNanosPerSecond;
    ASSERT_THAT(UpdateAttr(ctx_, row.id, bad), IsOk());
    EXPECT_THAT(CountRows(db_, absl::StrCat("inodes WHERE id = ", row.id,
                                            " AND attrs_valid = 0")),
                IsOkAndHolds(1));
  }
  EXPECT_THAT(
      CountRows(db_, absl::StrCat("inodes WHERE atime_ns >= ", kNanosPerSecond,
                                  " OR mtime_ns >= ", kNanosPerSecond,
                                  " OR ctime_ns >= ", kNanosPerSecond)),
      IsOkAndHolds(0));
}

// A statx with a time that is no time takes nothing of its attributes into
// the row: after a good fill, a bad one leaves the row's mode, size and
// times as the good one stored them, only unknown, by each writer that
// updates a row (UpdateAttr, UpsertInode's match) and never reported as
// filled.
TEST_F(MetadataCacheTest, ABadTimeStatxLeavesTheRowsAttributesAsTheyWere) {
  constexpr uint64_t kIno = 58;
  FileHandle handle = Handle("h58");
  ASSERT_OK_AND_ASSIGN(
      UpsertResult row,
      UpsertInode(ctx_, BeginFill(ctx_), handle, Stx(kIno, S_IFREG), 0,
                  StatOnDisk::kNotKnownToDiffer));
  ASSERT_OK_AND_ASSIGN(CachedAttr good, GetAttr(ctx_, row.id));
  constexpr uint64_t kBadSeed = 7;
  struct statx bad = Stx(kIno, S_IFREG | S_IRUSR | S_IWUSR, kBadSeed);
  bad.stx_mtime.tv_nsec = kNanosPerSecond;
  auto expect_untouched = [&](std::string_view writer) {
    ASSERT_OK_AND_ASSIGN(CachedAttr after, GetAttr(ctx_, row.id));
    EXPECT_FALSE(after.valid) << writer;
    EXPECT_EQ(after.st.st_mode, good.st.st_mode) << writer;
    EXPECT_EQ(after.st.st_size, good.st.st_size) << writer;
    EXPECT_THAT(after.times, Ne(std::nullopt)) << writer;
    EXPECT_THAT(after.times, Eq(good.times)) << writer;
    ASSERT_THAT(UpdateAttr(ctx_, row.id, Stx(kIno, S_IFREG)), IsOk());
  };
  ASSERT_THAT(UpdateAttr(ctx_, row.id, bad), IsOk());
  expect_untouched("UpdateAttr");
  ASSERT_THAT(UpsertInode(ctx_, BeginFill(ctx_), handle, bad, 0,
                          StatOnDisk::kNotKnownToDiffer),
              IsOk());
  expect_untouched("UpsertInode");
  CacheFill snapshot = BeginFill(ctx_);
  EXPECT_THAT(FillAttr(ctx_, snapshot, row.id, bad), IsOkAndHolds(false));
  expect_untouched("FillAttr");
}

// A statx whose time is no time, through WithStatx: the row's times stay,
// and the three timespecs as reported are kept apart for the one reply
// (StatOf sends them, nanoseconds of a second or more included).
// SameAttrs calls such a statx a difference.
TEST_F(MetadataCacheTest, AStatxTimeOfASecondOrMoreIsKeptApartByWithStatx) {
  constexpr uint64_t kIno = 57;
  ASSERT_OK_AND_ASSIGN(
      UpsertResult row,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h57"), Stx(kIno, S_IFREG), 0,
                  StatOnDisk::kNotKnownToDiffer));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, row.id));
  struct TimeMember {
    struct statx_timestamp statx::*reported;
    struct timespec stat::*replied;
  };
  std::array fields = {
      TimeMember{.reported = &statx::stx_atime, .replied = &stat::st_atim},
      TimeMember{.reported = &statx::stx_mtime, .replied = &stat::st_mtim},
      TimeMember{.reported = &statx::stx_ctime, .replied = &stat::st_ctim}};
  for (const TimeMember &field : fields) {
    struct statx bad = Stx(kIno, S_IFREG);
    (bad.*field.reported).tv_nsec = kNanosPerSecond;
    EXPECT_FALSE(SameAttrs(attr, bad));
    ReplyAttr fresh = WithStatx(attr, bad);
    ASSERT_THAT(fresh.raw_times, Ne(std::nullopt));
    EXPECT_THAT(fresh.attr.times, Ne(std::nullopt));
    EXPECT_THAT(fresh.attr.times, Eq(attr.times)) << "the row's times stay";
    ASSERT_OK_AND_ASSIGN(struct stat st, StatOf(fresh));
    for (const TimeMember &replied : fields) {
      bool is_bad = replied.reported == field.reported;
      EXPECT_EQ((st.*replied.replied).tv_sec,
                static_cast<time_t>((bad.*replied.reported).tv_sec));
      EXPECT_EQ((st.*replied.replied).tv_nsec,
                is_bad ? static_cast<long>(kNanosPerSecond)
                       : static_cast<long>((bad.*replied.reported).tv_nsec));
    }
  }
  // A good statx has none, after a bad one as before it.
  struct statx bad = Stx(kIno, S_IFREG);
  bad.stx_mtime.tv_nsec = kNanosPerSecond;
  ReplyAttr fresh = WithStatx(attr, bad);
  EXPECT_THAT(WithStatx(fresh.attr, Stx(kIno, S_IFREG)).raw_times,
              Eq(std::nullopt));
}

// The reply boundary: the struct stat a reply carries is built from the
// fields (StatFields has no timespecs to send instead); the three
// absl::Time values are sent as the timespecs they are, nanoseconds
// included.
TEST_F(MetadataCacheTest, StatOfSendsTheTimeFields) {
  CachedAttr attr;
  attr.st.st_mode = kPlainFileMode;
  attr.st.st_ino = kStatOfIno;
  attr.times =
      StatxTimeSet{.atime = TimeAt(kStxAtimeSeconds, kStxAtimeNanoseconds),
                   .mtime = TimeAt(kStxMtimeSeconds, kStxMtimeNanoseconds),
                   .ctime = TimeAt(kStxCtimeSeconds, kStxCtimeNanoseconds)};
  ASSERT_OK_AND_ASSIGN(struct stat st, StatOf(attr));
  EXPECT_EQ(st.st_ino, kStatOfIno);
  EXPECT_EQ(st.st_mode, kPlainFileMode);
  EXPECT_EQ(st.st_atim.tv_sec, kStxAtimeSeconds);
  EXPECT_EQ(st.st_atim.tv_nsec, kStxAtimeNanoseconds);
  EXPECT_EQ(st.st_mtim.tv_sec, kStxMtimeSeconds);
  EXPECT_EQ(st.st_mtim.tv_nsec, kStxMtimeNanoseconds);
  EXPECT_EQ(st.st_ctim.tv_sec, kStxCtimeSeconds);
  EXPECT_EQ(st.st_ctim.tv_nsec, kStxCtimeNanoseconds);
}

// A row that holds no times has none to reply: StatOf refuses it rather
// than send the epoch, or any other stand-in, for them.
TEST_F(MetadataCacheTest, StatOfRefusesARowWithNoTimes) {
  constexpr uint64_t kIno = 59;
  struct statx bad = Stx(kIno, S_IFREG);
  bad.stx_mtime.tv_nsec = kNanosPerSecond;
  ASSERT_OK_AND_ASSIGN(UpsertResult row,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h59"), bad, 0,
                                   StatOnDisk::kNotKnownToDiffer));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, row.id));
  EXPECT_THAT(StatOf(attr), StatusIs(absl::StatusCode::kInternal));
}

// The round trip: a statx through WithStatx and back through the
// reply boundary holds the statx's seconds and nanoseconds exactly, before
// 1970, at the last nanosecond of a second, and at the epoch.
TEST_F(MetadataCacheTest, StatxToCachedAttrToStatRoundTrips) {
  constexpr int64_t kBefore1970Seconds = -5;
  constexpr int64_t kBefore1970Nanoseconds = 123;
  constexpr int64_t kLastNanosecondSeconds = 1'700'000'001;
  constexpr int64_t kLastNanosecond = 999'999'999;
  const timespec times[] = {
      {.tv_sec = kBefore1970Seconds, .tv_nsec = kBefore1970Nanoseconds},
      {.tv_sec = kLastNanosecondSeconds, .tv_nsec = kLastNanosecond},
      {.tv_sec = 0, .tv_nsec = 0}};
  for (const timespec &ts : times) {
    SCOPED_TRACE(absl::StrCat(ts.tv_sec, ".", ts.tv_nsec));
    struct statx stx{};
    stx.stx_mask = STATX_BASIC_STATS;
    stx.stx_atime = {.tv_sec = ts.tv_sec,
                     .tv_nsec = static_cast<uint32_t>(ts.tv_nsec),
                     .__reserved = 0};
    stx.stx_mtime = {.tv_sec = ts.tv_sec,
                     .tv_nsec = static_cast<uint32_t>(ts.tv_nsec),
                     .__reserved = 0};
    stx.stx_ctime = {.tv_sec = ts.tv_sec,
                     .tv_nsec = static_cast<uint32_t>(ts.tv_nsec),
                     .__reserved = 0};
    ReplyAttr reply = WithStatx(CachedAttr{}, stx);
    ASSERT_OK_AND_ASSIGN(struct stat st, StatOf(reply));
    EXPECT_EQ(st.st_atim.tv_sec, ts.tv_sec);
    EXPECT_EQ(static_cast<long>(st.st_atim.tv_nsec), ts.tv_nsec);
    EXPECT_EQ(st.st_mtim.tv_sec, ts.tv_sec);
    EXPECT_EQ(static_cast<long>(st.st_mtim.tv_nsec), ts.tv_nsec);
    EXPECT_EQ(st.st_ctim.tv_sec, ts.tv_sec);
    EXPECT_EQ(static_cast<long>(st.st_ctim.tv_nsec), ts.tv_nsec);
  }
}

// SameAttrs compares the birth time with the other attributes: a birth time
// that differs in its nanoseconds alone is a difference, and the same one is
// not. A reply without a birth time keeps the row's known one (R2, via
// WithStatx; design note T7), so it is no difference either. A change time
// that alone differs is one too (the comparison before the birth time's).
TEST_F(MetadataCacheTest, SameAttrsComparesTheBirthTime) {
  constexpr uint64_t kBtimeIno = 44;
  struct statx stx = Stx(kBtimeIno, S_IFREG);
  ASSERT_OK_AND_ASSIGN(UpsertResult row,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h44"), stx, 0,
                                   StatOnDisk::kNotKnownToDiffer));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, row.id));
  EXPECT_TRUE(SameAttrs(attr, stx));
  stx.stx_btime.tv_nsec -= 1;
  EXPECT_FALSE(SameAttrs(attr, stx));
  EXPECT_TRUE(SameAttrs(attr, WithoutBtime(stx)));
  stx = Stx(kBtimeIno, S_IFREG);
  stx.stx_ctime.tv_nsec -= 1;
  EXPECT_FALSE(SameAttrs(attr, stx));
}

// SameAttrs is false when any one attribute alone differs, and true when
// none does: each field of the statx is changed by itself, so that a
// comparison that dropped out of SameAttrs would go unnoticed nowhere (the
// guests' coverage showed st_uid, st_gid, st_rdev and st_blksize never alone
// different in any test).
TEST_F(MetadataCacheTest, SameAttrsIsFalseForEachAttributeThatAloneDiffers) {
  constexpr uint64_t kIno = 61;
  struct statx stx = Stx(kIno, S_IFREG);
  ASSERT_OK_AND_ASSIGN(UpsertResult row,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h61"), stx, 0,
                                   StatOnDisk::kNotKnownToDiffer));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, row.id));
  EXPECT_TRUE(SameAttrs(attr, stx));
  auto differs = [&](std::string_view field,
                     absl::FunctionRef<void(struct statx &)> change) {
    struct statx other = stx;
    change(other);
    EXPECT_FALSE(SameAttrs(attr, other)) << field << " alone differs";
  };
  differs("mode", [](struct statx &x) { x.stx_mode ^= 01; });
  differs("nlink", [](struct statx &x) { x.stx_nlink += 1; });
  differs("uid", [](struct statx &x) { x.stx_uid += 1; });
  differs("gid", [](struct statx &x) { x.stx_gid += 1; });
  differs("rdev major", [](struct statx &x) { x.stx_rdev_major += 1; });
  differs("rdev minor", [](struct statx &x) { x.stx_rdev_minor += 1; });
  differs("size", [](struct statx &x) { x.stx_size += 1; });
  differs("blocks", [](struct statx &x) { x.stx_blocks += 1; });
  differs("blksize", [](struct statx &x) { x.stx_blksize += 1; });
  differs("atime", [](struct statx &x) { x.stx_atime.tv_nsec += 1; });
  differs("mtime", [](struct statx &x) { x.stx_mtime.tv_nsec += 1; });
  differs("ctime", [](struct statx &x) { x.stx_ctime.tv_nsec += 1; });
  differs("btime", [](struct statx &x) { x.stx_btime.tv_nsec -= 1; });
  differs("btime seconds", [](struct statx &x) { x.stx_btime.tv_sec += 1; });
}

// Both sides unknown agree; two known birth times that differ in the
// seconds, or only in the nanoseconds, do not.
TEST_F(MetadataCacheTest, SameAttrsComparesUnknownAndNanosecondBirthTimes) {
  constexpr uint64_t kBtimeIno = 46;
  constexpr uint64_t kKnownIno = 47;
  struct statx stx = WithoutBtime(Stx(kBtimeIno, S_IFREG));
  ASSERT_OK_AND_ASSIGN(UpsertResult row,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h46"), stx, 0,
                                   StatOnDisk::kNotKnownToDiffer));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, row.id));
  EXPECT_THAT(attr.btime, Eq(std::nullopt));
  EXPECT_TRUE(SameAttrs(attr, stx));
  ASSERT_OK_AND_ASSIGN(
      UpsertResult known,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h47"), Stx(kKnownIno, S_IFREG),
                  0, StatOnDisk::kNotKnownToDiffer));
  ASSERT_OK_AND_ASSIGN(CachedAttr known_attr, GetAttr(ctx_, known.id));
  struct statx other = Stx(kKnownIno, S_IFREG);
  other.stx_btime.tv_nsec -= 1;
  EXPECT_FALSE(SameAttrs(known_attr, other));
  other = Stx(kKnownIno, S_IFREG);
  other.stx_btime.tv_sec -= 1;
  EXPECT_FALSE(SameAttrs(known_attr, other));
}

// T15: a stub refused again with attributes that carry no birth time takes
// none; it does not keep the birth time it had.
TEST_F(MetadataCacheTest, SetRefusedOverwritesAnotherRootsBirthTime) {
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", 42));
  ASSERT_OK_AND_ASSIGN(
      InodeId mp,
      SetRefused(ctx_, dir, "mp", Stx(2, S_IFDIR | 0755), Sub(300)));
  ASSERT_THAT(SetRefused(ctx_, dir, "mp", WithoutBtime(Stx(2, S_IFDIR | 0755)),
                         Sub(300)),
              IsOkAndHolds(mp));
  EXPECT_THAT(
      CountRows(db_, absl::StrCat("subvolumes WHERE id = ", mp,
                                  " AND btime_s IS NULL AND btime_ns IS NULL")),
      IsOkAndHolds(1));
}

// --- Birth-time design note, S2's red tests ---------------------------------

// T1 (C1a): a poisoned upsert stores no birth time, so the reported upsert
// of the same object finds its row again instead of making a new one.
TEST_F(MetadataCacheTest, UpsertIgnoresAnUnreportedBirthTime) {
  ASSERT_OK_AND_ASSIGN(UpsertResult first,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h45"),
                                   PoisonBtime(Stx(45, S_IFREG)), 0,
                                   StatOnDisk::kNotKnownToDiffer));
  ASSERT_OK_AND_ASSIGN(
      UpsertResult second,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h45"), Stx(45, S_IFREG), 0,
                  StatOnDisk::kNotKnownToDiffer));
  EXPECT_FALSE(second.created);
  EXPECT_EQ(second.id, first.id);
}

// T5 (C2a): an upsert whose reply omits the birth time keeps the row's
// known one (R2).
TEST_F(MetadataCacheTest, UpsertKeepsAKnownBirthTimeOnOmission) {
  ASSERT_OK_AND_ASSIGN(
      UpsertResult row,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h46"), Stx(46, S_IFREG), 0,
                  StatOnDisk::kNotKnownToDiffer));
  ASSERT_OK_AND_ASSIGN(UpsertResult again,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h46"),
                                   WithoutBtime(Stx(46, S_IFREG, 5)), 0,
                                   StatOnDisk::kNotKnownToDiffer));
  ASSERT_FALSE(again.created);
  EXPECT_THAT(CountRows(db_, absl::StrCat("inodes WHERE id = ", row.id, " AND ",
                                          StxBtimeColumns(46))),
              IsOkAndHolds(1));
}

// T6 (C2b): an attribute statx without a birth time keeps the row's known
// one (R2), as the writers that use kAttrAssignments keep it.
TEST_F(MetadataCacheTest, UpdateAttrKeepsAKnownBirthTime) {
  ASSERT_OK_AND_ASSIGN(
      UpsertResult row,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h47"), Stx(47, S_IFREG), 0,
                  StatOnDisk::kNotKnownToDiffer));
  ASSERT_THAT(UpdateAttr(ctx_, row.id, WithoutBtime(Stx(47, S_IFREG, 5))),
              IsOk());
  EXPECT_THAT(CountRows(db_, absl::StrCat("inodes WHERE id = ", row.id, " AND ",
                                          StxBtimeColumns(47))),
              IsOkAndHolds(1));
}

// T7 (C2b): SameAttrs of a row that knows a birth time and a reply without
// one is no difference: the held fill skips instead of writing 0 over it.
TEST_F(MetadataCacheTest, SameAttrsIgnoresAnOmittedBirthTime) {
  ASSERT_OK_AND_ASSIGN(
      UpsertResult row,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h48"), Stx(48, S_IFREG), 0,
                  StatOnDisk::kNotKnownToDiffer));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, row.id));
  EXPECT_TRUE(SameAttrs(attr, WithoutBtime(Stx(48, S_IFREG))));
}

// T8 (C3): a reported birth time of 0,0 (the epoch, R1) is a known value:
// another known birth time on the same identity is another object.
TEST_F(MetadataCacheTest, UpsertTellsAnEpochZeroBirthTimeFromAnother) {
  // chosen: the epoch, and another known birth time a nanosecond later, on
  // one identity (Stx's own birth time differs from both).
  constexpr uint64_t kEpochIno = 49;
  struct statx epoch = Stx(kEpochIno, S_IFREG);
  epoch.stx_btime = {.tv_sec = 0, .tv_nsec = 0, .__reserved = 0};
  ASSERT_OK_AND_ASSIGN(
      UpsertResult first,
      UpsertInode(ctx_, BeginFill(ctx_), Handle(absl::StrCat("h", kEpochIno)),
                  epoch, 0, StatOnDisk::kNotKnownToDiffer));
  struct statx another = Stx(kEpochIno, S_IFREG);
  another.stx_btime = {.tv_sec = 0, .tv_nsec = 1, .__reserved = 0};
  ASSERT_OK_AND_ASSIGN(
      UpsertResult second,
      UpsertInode(ctx_, BeginFill(ctx_), Handle(absl::StrCat("h", kEpochIno)),
                  another, 0, StatOnDisk::kNotKnownToDiffer));
  EXPECT_TRUE(second.created);
  EXPECT_NE(second.id, first.id);
}

// T11 (C4): a poisoned attribute statx stores no birth time: the row keeps
// the known one it had (R2, the keep rule in kAttrAssignments, as T6 for an
// omitted one and T27 for the root row). What must not appear is the dummy
// the raw field would bind.
TEST_F(MetadataCacheTest, UpdateAttrIgnoresAnUnreportedBirthTime) {
  ASSERT_OK_AND_ASSIGN(
      UpsertResult row,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h50"), Stx(50, S_IFREG), 0,
                  StatOnDisk::kNotKnownToDiffer));
  ASSERT_THAT(UpdateAttr(ctx_, row.id, PoisonBtime(Stx(50, S_IFREG, 5))),
              IsOk());
  EXPECT_THAT(CountRows(db_, absl::StrCat("inodes WHERE id = ", row.id, " AND ",
                                          StxBtimeColumns(50))),
              IsOkAndHolds(1));
}

// T12 (C4): SameAttrs of a row that knows a birth time and a poisoned reply
// is no difference: the held fill does not write the dummy.
TEST_F(MetadataCacheTest, SameAttrsIgnoresAnUnreportedBirthTime) {
  ASSERT_OK_AND_ASSIGN(
      UpsertResult row,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h51"), Stx(51, S_IFREG), 0,
                  StatOnDisk::kNotKnownToDiffer));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, row.id));
  EXPECT_TRUE(SameAttrs(attr, PoisonBtime(Stx(51, S_IFREG))));
}

// T13 (C5a): a poisoned boundary root's statx stores no birth time in the
// stub, new or refused again.
TEST_F(MetadataCacheTest, SetRefusedIgnoresAnUnreportedBirthTime) {
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", 52));
  ASSERT_OK_AND_ASSIGN(
      InodeId mp, SetRefused(ctx_, dir, "mp",
                             PoisonBtime(Stx(2, S_IFDIR | 0755)), Sub(300)));
  EXPECT_THAT(
      CountRows(db_, absl::StrCat("subvolumes WHERE id = ", mp,
                                  " AND btime_s IS NULL AND btime_ns IS NULL")),
      IsOkAndHolds(1));
  ASSERT_THAT(SetRefused(ctx_, dir, "mp",
                         PoisonBtime(Stx(2, S_IFDIR | 0755, 5)), Sub(300)),
              IsOkAndHolds(mp));
  EXPECT_THAT(
      CountRows(db_, absl::StrCat("subvolumes WHERE id = ", mp,
                                  " AND btime_s IS NULL AND btime_ns IS NULL")),
      IsOkAndHolds(1));
}

// T23 (C9a, C9b): UpsertRoot stores only a reported birth time: a poisoned
// one is not stored, and one the reply omits keeps the reported value.
TEST_F(MetadataCacheTest, UpsertRootKeepsOnlyAReportedBirthTime) {
  ASSERT_THAT(UpsertRoot(ctx_, BeginFill(ctx_), Handle("root"),
                         PoisonBtime(Stx(kRootIno, S_IFDIR)), 0),
              IsOk());
  EXPECT_THAT(CountRows(db_, absl::StrCat("inodes WHERE id = ", kRootInode,
                                          " AND btime_s IS NULL AND"
                                          " btime_ns IS NULL")),
              IsOkAndHolds(1));
  ASSERT_THAT(UpsertRoot(ctx_, BeginFill(ctx_), Handle("root"),
                         Stx(kRootIno, S_IFDIR), 0),
              IsOk());
  EXPECT_THAT(CountRows(db_, absl::StrCat("inodes WHERE id = ", kRootInode,
                                          " AND ", StxBtimeColumns(kRootIno))),
              IsOkAndHolds(1));
  ASSERT_THAT(UpsertRoot(ctx_, BeginFill(ctx_), Handle("root"),
                         WithoutBtime(Stx(kRootIno, S_IFDIR, 5)), 0),
              IsOk());
  EXPECT_THAT(CountRows(db_, absl::StrCat("inodes WHERE id = ", kRootInode,
                                          " AND ", StxBtimeColumns(kRootIno))),
              IsOkAndHolds(1));
}

// The root is outside every mountpoint name from the first start on, by the
// link count that UpsertRoot records, whatever times the backing gives: so its
// first attributes stay, and nothing looks above it.
TEST_F(MetadataCacheTest, TheRootOfANewCacheIsKnownToBeOutside) {
  ctx_.mountpoints.names.insert("mp");
  struct statx bad = Stx(kRootIno, S_IFDIR);
  bad.stx_mtime.tv_nsec = kNanosPerSecond;
  ASSERT_THAT(UpsertRoot(ctx_, BeginFill(ctx_), Handle("root"), bad, 0),
              IsOk());
  EXPECT_THAT(KnownOutside(ctx_, kRootInode), IsOkAndHolds(true));
  ASSERT_THAT(UpdateAttr(ctx_, kRootInode, Stx(kRootIno, S_IFDIR)), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, kRootInode));
  EXPECT_TRUE(attr.valid);
}

// T24 (C9c): a poisoned statx reinstates the row with no birth time.
TEST_F(MetadataCacheTest, ReinstateInodeIgnoresAnUnreportedBirthTime) {
  // chosen: an id and an identity nothing else in this test holds;
  // ReinstateInode is an INSERT, so both must be free (schema.sql's
  // inodes: the id's primary key, the identity's UNIQUE).
  ASSERT_THAT(ReinstateInode(ctx_, AnswerMark(ctx_.answers, 777), 777, 7,
                             Handle("h777"), PoisonBtime(Stx(777, S_IFREG)), 0,
                             ReinstatedHold::kWritten),
              IsOk());
  EXPECT_THAT(CountRows(db_,
                        "inodes WHERE id = 777 AND btime_s IS NULL AND"
                        " btime_ns IS NULL"),
              IsOkAndHolds(1));
}

// T25, a guard with no case: SameAttrs of a row with no birth time and a
// reply with one is a difference, so the held fill still learns a birth
// time once WithStatx keeps the row's known one (it keeps only when the
// reply has none).
TEST_F(MetadataCacheTest, SameAttrsLearnsAReportedBirthTime) {
  ASSERT_OK_AND_ASSIGN(UpsertResult row,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h53"),
                                   WithoutBtime(Stx(53, S_IFREG)), 0,
                                   StatOnDisk::kNotKnownToDiffer));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, row.id));
  ASSERT_THAT(attr.btime, Eq(std::nullopt));
  EXPECT_FALSE(SameAttrs(attr, Stx(53, S_IFREG)));
}

// A refused dentry's stub. SetRefused records it with the refusal (the
// subvolume's nodeid and generation, its root's attributes), keeps it while
// the name stays refused (refreshing the attributes), and drops it with the
// refusal, however that goes.
TEST_F(MetadataCacheTest, StubsLiveWithTheirRefusals) {
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", 40));
  ASSERT_OK_AND_ASSIGN(
      InodeId mp,
      SetRefused(ctx_, dir, "mp", Stx(2, S_IFDIR | 0751, 1), Sub(300)));
  ASSERT_OK_AND_ASSIGN(
      InodeId sv,
      SetRefused(ctx_, dir, "sv", Stx(256, S_IFDIR | 0700, 2), Sub(301)));
  EXPECT_EQ(mp, StubId(Sub(300)));
  EXPECT_EQ(sv, StubId(Sub(301)));
  EXPECT_EQ(static_cast<uint64_t>(mp), kSubvolumeNodeidBase + 300);

  ASSERT_OK_AND_ASSIGN(SubvolumeRow row, GetSubvolume(ctx_, mp));
  EXPECT_EQ(row.id, mp);
  EXPECT_EQ(row.parent, dir);
  EXPECT_EQ(row.name, "mp");
  EXPECT_TRUE(row.attr.valid);
  EXPECT_EQ(row.attr.fuse_gen, Sub(300).generation);
  EXPECT_EQ(row.attr.st.st_ino, kSubvolumeNodeidBase + 300);
  EXPECT_EQ(row.attr.st.st_mode, S_IFDIR | 0751u);
  EXPECT_EQ(row.attr.st.st_uid, 1001u);
  EXPECT_THAT(
      CachedLookup(ctx_, dir, "mp"),
      IsOkAndHolds(::testing::AllOf(IsLookup(LookupResult::Kind::kRefused),
                                    ::testing::Field(&LookupResult::id, mp))));

  // Refused again: the same stub, attributes refreshed.
  ASSERT_THAT(SetRefused(ctx_, dir, "mp", Stx(2, S_IFDIR | 0755, 3), Sub(300)),
              IsOkAndHolds(mp));
  ASSERT_OK_AND_ASSIGN(SubvolumeRow again, GetSubvolume(ctx_, mp));
  EXPECT_EQ(again.attr.fuse_gen, row.attr.fuse_gen);
  EXPECT_EQ(again.attr.st.st_mode, S_IFDIR | 0755u);
  EXPECT_EQ(again.attr.st.st_uid, 1003u);

  // Merely forgotten (a mutation's phase 1, ForgetNegativeDentries before
  // a relisting): the row stays, so a kernel holding the nodeid is still
  // answered, and the name reads unknown.
  ASSERT_THAT(MarkUnknown(ctx_, dir, std::vector<std::string>{"mp"}), IsOk());
  EXPECT_THAT(GetSubvolume(ctx_, mp), IsOk());
  ASSERT_THAT(ForgetNegativeDentries(ctx_, dir), IsOk());
  EXPECT_THAT(GetSubvolume(ctx_, sv), IsOk());
  EXPECT_THAT(CachedLookup(ctx_, dir, "sv"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
  ASSERT_THAT(SetRefused(ctx_, dir, "mp", Stx(2, S_IFDIR | 0751), Sub(300)),
              IsOkAndHolds(mp));
  ASSERT_OK_AND_ASSIGN(SubvolumeRow kept, GetSubvolume(ctx_, mp));
  EXPECT_EQ(kept.attr.fuse_gen, row.attr.fuse_gen);

  // Relisted as something else, or gone: no stub.
  ASSERT_THAT(SetNegative(ctx_, dir, "mp"), IsOk());
  EXPECT_THAT(GetSubvolume(ctx_, mp), StatusIs(absl::StatusCode::kNotFound));
  ASSERT_THAT(PruneDentriesNotIn(ctx_, dir, {}), IsOk());
  EXPECT_THAT(GetSubvolume(ctx_, sv), StatusIs(absl::StatusCode::kNotFound));

  // The same subvolume refused again after its row went: the same identity,
  // derived again, not stored (a wiped cache derives it too).
  ASSERT_THAT(SetRefused(ctx_, dir, "mp", Stx(2, S_IFDIR | 0751), Sub(300)),
              IsOkAndHolds(mp));
  // And it goes with its directory.
  ASSERT_THAT(InvalidateInode(ctx_, dir), IsOk());
  EXPECT_THAT(GetSubvolume(ctx_, mp), StatusIs(absl::StatusCode::kNotFound));
}

// A name refused as another subvolume than its row's (deleted and made
// again behind dcfs's back, on a new tree id) is that one's stub: the old
// nodeid has no row any more, so a kernel holding it gets ESTALE.
TEST_F(MetadataCacheTest, ANameRefusedAsAnotherSubvolumeTakesItsIdentity) {
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", 40));
  ASSERT_OK_AND_ASSIGN(
      InodeId old,
      SetRefused(ctx_, dir, "sv", Stx(256, S_IFDIR | 0700), Sub(300)));
  ASSERT_OK_AND_ASSIGN(
      InodeId made,
      SetRefused(ctx_, dir, "sv", Stx(256, S_IFDIR | 0755), Sub(301)));
  EXPECT_EQ(made, StubId(Sub(301)));
  EXPECT_THAT(GetSubvolume(ctx_, old), StatusIs(absl::StatusCode::kNotFound));
  ASSERT_OK_AND_ASSIGN(SubvolumeRow row, GetSubvolume(ctx_, made));
  EXPECT_EQ(row.attr.fuse_gen, Sub(301).generation);
  EXPECT_EQ(row.attr.st.st_mode, S_IFDIR | 0755u);
  EXPECT_THAT(CachedLookup(ctx_, dir, "sv"),
              IsOkAndHolds(::testing::Field(&LookupResult::id, made)));
}

// One nodeid at two names (every snapshot placeholder's, or a subvolume
// moved behind dcfs's back): each name has its row, and the nodeid answers
// with the one inserted last.
TEST_F(MetadataCacheTest, ANodeidAtTwoNamesAnswersWithTheLastInserted) {
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", 40));
  ASSERT_OK_AND_ASSIGN(
      InodeId first,
      SetRefused(ctx_, dir, "p1", Stx(2, S_IFDIR | 0700), Sub(2)));
  ASSERT_OK_AND_ASSIGN(
      InodeId second,
      SetRefused(ctx_, dir, "p2", Stx(2, S_IFDIR | 0755), Sub(2)));
  EXPECT_EQ(first, second);
  ASSERT_OK_AND_ASSIGN(SubvolumeRow row, GetSubvolume(ctx_, first));
  EXPECT_EQ(row.name, "p2");
  EXPECT_EQ(row.attr.st.st_mode, S_IFDIR | 0755u);
  EXPECT_THAT(ListNames(ctx_, dir), ElementsAre("p1", "p2"));
  // Either name gone leaves the other's row.
  ASSERT_THAT(SetNegative(ctx_, dir, "p2"), IsOk());
  ASSERT_OK_AND_ASSIGN(SubvolumeRow left, GetSubvolume(ctx_, first));
  EXPECT_EQ(left.name, "p1");
}

// Snapshot placeholders have no identity to derive: each gets its own
// nodeid from kPlaceholderNodeidBase up, kept while its name is refused or
// forgotten, and not handed out again in the cache once its row went.
TEST_F(MetadataCacheTest, EachPlaceholderHasANodeidOfItsOwn) {
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", 40));
  ASSERT_OK_AND_ASSIGN(
      InodeId p1,
      SetRefused(ctx_, dir, "p1", Stx(2, S_IFDIR | 0755), Placeholder{}));
  ASSERT_OK_AND_ASSIGN(
      InodeId p2,
      SetRefused(ctx_, dir, "p2", Stx(2, S_IFDIR | 0755), Placeholder{}));
  EXPECT_EQ(static_cast<uint64_t>(p1), kPlaceholderNodeidBase);
  EXPECT_EQ(static_cast<uint64_t>(p2), kPlaceholderNodeidBase + 1);
  EXPECT_TRUE(IsPlaceholderStub(p1));
  EXPECT_FALSE(IsPlaceholderStub(StubId(Sub(300))));
  ASSERT_OK_AND_ASSIGN(SubvolumeRow row, GetSubvolume(ctx_, p1));
  EXPECT_EQ(row.name, "p1");
  EXPECT_NE(row.attr.fuse_gen, 0U);
  // Refused again, or forgotten and refused again: the same nodeid.
  EXPECT_THAT(
      SetRefused(ctx_, dir, "p1", Stx(2, S_IFDIR | 0755), Placeholder{}),
      IsOkAndHolds(p1));
  ASSERT_THAT(ForgetNegativeDentries(ctx_, dir), IsOk());
  EXPECT_THAT(
      SetRefused(ctx_, dir, "p1", Stx(2, S_IFDIR | 0755), Placeholder{}),
      IsOkAndHolds(p1));
  // Gone and back: a new one, never p1 again.
  ASSERT_THAT(SetNegative(ctx_, dir, "p1"), IsOk());
  ASSERT_OK_AND_ASSIGN(
      InodeId back,
      SetRefused(ctx_, dir, "p1", Stx(2, S_IFDIR | 0755), Placeholder{}));
  EXPECT_EQ(static_cast<uint64_t>(back), kPlaceholderNodeidBase + 2);
  // A subvolume made at a placeholder's name takes its derived identity,
  // and a placeholder there again a new nodeid.
  EXPECT_THAT(SetRefused(ctx_, dir, "p2", Stx(256, S_IFDIR | 0755), Sub(300)),
              IsOkAndHolds(StubId(Sub(300))));
  EXPECT_THAT(
      SetRefused(ctx_, dir, "p2", Stx(2, S_IFDIR | 0755), Placeholder{}),
      IsOkAndHolds(static_cast<InodeId>(kPlaceholderNodeidBase + 3)));
}

// A placeholder's generation is drawn at random and nonzero, as an inode
// row's is (schema.sql's identity model), and kept with its nodeid: when
// the counter hands the nodeid out again (a wipe resets it, a power loss
// rolls it back), the new placeholder has another generation, so an NFS
// handle of the old one is stale (fs/fuse/inode.c:fuse_get_dentry compares
// only the generation; formal/known_bugs/ident_placeholder_fixed_generation).
TEST_F(MetadataCacheTest, APlaceholdersGenerationIsDrawnForEachNewRow) {
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", 40));
  ASSERT_OK_AND_ASSIGN(
      InodeId p1,
      SetRefused(ctx_, dir, "p1", Stx(2, S_IFDIR | 0755), Placeholder{}));
  ASSERT_OK_AND_ASSIGN(SubvolumeRow first, GetSubvolume(ctx_, p1));
  EXPECT_NE(first.attr.fuse_gen, 0U);
  ASSERT_THAT(
      SetRefused(ctx_, dir, "p1", Stx(2, S_IFDIR | 0755), Placeholder{}),
      IsOkAndHolds(p1));
  ASSERT_OK_AND_ASSIGN(SubvolumeRow again, GetSubvolume(ctx_, p1));
  EXPECT_EQ(again.attr.fuse_gen, first.attr.fuse_gen);

  // The counter handing p1's nodeid out again, to another placeholder, as
  // after a wipe: no subvolume row and no counter.
  ASSERT_THAT(SetNegative(ctx_, dir, "p1"), IsOk());
  ASSERT_THAT(
      db_.ExecScript("DELETE FROM subvolumes; "
                     "UPDATE cache_state SET last_placeholder_id = NULL"),
      IsOk());
  ASSERT_THAT(CountRows(db_, "subvolumes"), IsOkAndHolds(0));
  ASSERT_OK_AND_ASSIGN(
      InodeId p2,
      SetRefused(ctx_, dir, "p2", Stx(2, S_IFDIR | 0755), Placeholder{}));
  ASSERT_EQ(p2, p1);
  ASSERT_OK_AND_ASSIGN(SubvolumeRow second, GetSubvolume(ctx_, p2));
  EXPECT_NE(second.attr.fuse_gen, 0U);
  EXPECT_NE(second.attr.fuse_gen, first.attr.fuse_gen);
}

// The read of the last placeholder's nodeid that fails (no such column, for
// that one step) fails that SetRefused alone, not the next too.
TEST_F(MetadataCacheTest, APlaceholderAfterOneThatFailedIsMade) {
  constexpr uint64_t kSomeIno = 2;
  constexpr mode_t kDirectory = S_IFDIR | 0755;
  auto refuse = [&](std::string_view name) {
    return SetRefused(ctx_, kRootInode, name, Stx(kSomeIno, kDirectory),
                      Placeholder{});
  };
  ASSERT_THAT(refuse("p1"), IsOk());
  ASSERT_THAT(db_.Exec("ALTER TABLE cache_state "
                       "RENAME COLUMN last_placeholder_id TO taken"),
              IsOk());
  EXPECT_THAT(refuse("p2"), Not(IsOk()));
  ASSERT_THAT(db_.Exec("ALTER TABLE cache_state "
                       "RENAME COLUMN taken TO last_placeholder_id"),
              IsOk());
  EXPECT_THAT(refuse("p2"), IsOk());
}

// Without its counter a placeholder gets no nodeid, which may be another's.
TEST_F(MetadataCacheTest, APlaceholderWithoutItsCounterIsNotMade) {
  constexpr uint64_t kSomeIno = 2;
  ASSERT_THAT(db_.Exec("DELETE FROM cache_state"), IsOk());
  EXPECT_THAT(SetRefused(ctx_, kRootInode, "p1", Stx(kSomeIno, S_IFDIR | 0755),
                         Placeholder{}),
              StatusIs(absl::StatusCode::kInternal));
}

// The directories with unknown names, one after the other, or why they cannot
// be read.
TEST_F(MetadataCacheTest, TheDirectoriesWithUnknownNamesAreFoundInOrder) {
  ASSERT_OK_AND_ASSIGN(InodeId first, MakeDir(kRootInode, "first", 40));
  ASSERT_OK_AND_ASSIGN(InodeId second, MakeDir(kRootInode, "second", 41));
  ASSERT_THAT(db_.Exec("ALTER TABLE dentries RENAME TO taken"), IsOk());
  EXPECT_THAT(NextWithUnknownNames(ctx_, 0), Not(IsOk()));
  ASSERT_THAT(db_.Exec("ALTER TABLE taken RENAME TO dentries"), IsOk());
  EXPECT_THAT(NextWithUnknownNames(ctx_, 0), IsOkAndHolds(Eq(std::nullopt)));
  for (InodeId dir : {second, first}) {
    ASSERT_THAT(MarkUnknown(ctx_, dir, std::vector<std::string>{"a", "b"}),
                IsOk());
  }
  EXPECT_THAT(NextWithUnknownNames(ctx_, 0), IsOkAndHolds(first));
  EXPECT_THAT(NextWithUnknownNames(ctx_, first), IsOkAndHolds(second));
  EXPECT_THAT(NextWithUnknownNames(ctx_, second),
              IsOkAndHolds(Eq(std::nullopt)));
}

// Recovery makes a dirty directory's names unknown, a refused one too. Its stub
// stays until the name is known again, as after a mutation's phase 1.
TEST_F(MetadataCacheTest, RecoveryForgetsARefusalAndKeepsItsStub) {
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", 40));
  ASSERT_OK_AND_ASSIGN(
      InodeId mp,
      SetRefused(ctx_, dir, "mp", Stx(2, S_IFDIR | 0751), Sub(300)));
  const InodeId ids[] = {dir};
  ASSERT_THAT(MarkDirty(ctx_, ids), IsOk());
  ASSERT_THAT(RecoverDirty(ctx_), IsOkAndHolds(1));
  EXPECT_THAT(GetSubvolume(ctx_, mp), IsOk());
  EXPECT_THAT(CachedLookup(ctx_, dir, "mp"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
}

// Step 23.3: the access time a read open records (TouchAtime).
TEST_F(MetadataCacheTest, TouchAtimeFollowsTheMountsRule) {
  constexpr uint64_t kIno = 50;
  // Stx's times: atime ...001.111, mtime ...002.222, ctime ...003.333.
  struct statx stx = Stx(kIno, kFileMode);
  ASSERT_OK_AND_ASSIGN(UpsertResult r,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h50"), stx, 0,
                                   StatOnDisk::kNotKnownToDiffer));
  auto atime = [&]() -> int64_t {
    absl::StatusOr<CachedAttr> attr = GetAttr(ctx_, r.id);
    EXPECT_THAT(attr,
                IsOkAndHolds(Field(&CachedAttr::times, Ne(std::nullopt))));
    return attr.ok() && attr->times.has_value()
               ? absl::ToUnixSeconds(attr->times->atime)
               : -1;
  };
  const struct timespec soon = {.tv_sec = 1'700'000'010, .tv_nsec = 5};
  // Not after mtime: updated.
  EXPECT_THAT(Touch(ctx_, r.id, soon, Stamps),
              IsOkAndHolds(AtimeTouch::kMoved));
  EXPECT_EQ(atime(), soon.tv_sec);
  // After mtime and ctime, within the day: kept.
  const struct timespec later = {.tv_sec = soon.tv_sec + 3600, .tv_nsec = 0};
  EXPECT_THAT(Touch(ctx_, r.id, later, Stamps),
              IsOkAndHolds(AtimeTouch::kNotDue));
  EXPECT_EQ(atime(), soon.tv_sec);
  // Review L7: deciding to keep it takes no write transaction (every read
  // OPEN asks): it works on a read-only connection.
  ASSERT_THAT(db_.Exec("PRAGMA query_only = 1"), IsOk());
  // Another count of changes than any, so the row is read.
  ctx_.atimes_not_due.Keep({.id = r.id, .changes = -1}, 0);
  EXPECT_THAT(Touch(ctx_, r.id, later, Stamps),
              IsOkAndHolds(AtimeTouch::kNotDue));
  ASSERT_THAT(db_.Exec("PRAGMA query_only = 0"), IsOk());
  // A day old: updated.
  const struct timespec next_day = {.tv_sec = soon.tv_sec + 86400,
                                    .tv_nsec = 0};
  EXPECT_THAT(Touch(ctx_, r.id, next_day, Stamps),
              IsOkAndHolds(AtimeTouch::kMoved));
  EXPECT_EQ(atime(), next_day.tv_sec);
  // strictatime: always; noatime: never.
  ctx_.atime = AtimePolicy::kStrict;
  const struct timespec a_second = {.tv_sec = next_day.tv_sec + 1,
                                    .tv_nsec = 0};
  EXPECT_THAT(Touch(ctx_, r.id, a_second, Stamps),
              IsOkAndHolds(AtimeTouch::kMoved));
  EXPECT_EQ(atime(), a_second.tv_sec);
  ctx_.atime = AtimePolicy::kNever;
  EXPECT_THAT(Touch(ctx_, r.id,
                    {.tv_sec = a_second.tv_sec + 99999, .tv_nsec = 0}, Stamps),
              IsOkAndHolds(AtimeTouch::kNotDue));
  EXPECT_EQ(atime(), a_second.tv_sec);
  ctx_.atime = AtimePolicy::kRelative;
  // Unknown attributes are left alone, and said to be so.
  ASSERT_THAT(MarkAttrsUnknown(ctx_, r.id), IsOk());
  EXPECT_THAT(Touch(ctx_, r.id,
                    {.tv_sec = a_second.tv_sec + 99999, .tv_nsec = 0}, Stamps),
              IsOkAndHolds(AtimeTouch::kUnknownAttrs));
  // No row.
  EXPECT_THAT(Touch(ctx_, 9999, soon, Stamps),
              StatusIs(absl::StatusCode::kNotFound));
  ctx_.atime = AtimePolicy::kNever;
  EXPECT_THAT(Touch(ctx_, 9999, soon, Stamps),
              StatusIs(absl::StatusCode::kNotFound));
}

// Counts the statement steps of a connection.
class StepCount final : public ProtocolEvents {
 public:
  void SqliteStep(std::string_view /*sql*/) override { ++steps; }
  int steps = 0;
};

// While no row changes, a time that was not due is not until it is a day old,
// and the row is not read again. A change of any row ends that. A read of a
// symlink's target says it too, if the times are known.
TEST_F(MetadataCacheTest, ATimeThatIsNotDueIsNotAskedForAgain) {
  constexpr uint64_t kIno = 52;  // chosen
  constexpr struct timespec kFirst = {.tv_sec = kStxCtimeSeconds + 1,
                                      .tv_nsec = 0};
  constexpr struct timespec kSecond = {.tv_sec = kStxCtimeSeconds + 2,
                                       .tv_nsec = 0};
  ASSERT_OK_AND_ASSIGN(
      UpsertResult row,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h52"), Stx(kIno, S_IFDIR), 0,
                  StatOnDisk::kNotKnownToDiffer));
  ASSERT_THAT(Touch(ctx_, row.id, kFirst, Stamps),
              IsOkAndHolds(AtimeTouch::kMoved));
  ASSERT_THAT(Touch(ctx_, row.id, kSecond, Stamps),
              IsOkAndHolds(AtimeTouch::kNotDue));
  StepCount count;
  db_.set_observer(&count);
  EXPECT_THAT(Touch(ctx_, row.id, kSecond, Stamps),
              IsOkAndHolds(AtimeTouch::kNotDue));
  EXPECT_EQ(count.steps, 0);
  db_.set_observer(nullptr);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, row.id), IsOk());
  EXPECT_THAT(Touch(ctx_, row.id, kSecond, Stamps),
              IsOkAndHolds(AtimeTouch::kUnknownAttrs));

  constexpr uint64_t kLinkIno = 57;  // chosen
  ASSERT_OK_AND_ASSIGN(
      UpsertResult link,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h57"), Stx(kLinkIno, S_IFLNK),
                  0, StatOnDisk::kNotKnownToDiffer));
  ASSERT_THAT(SetSymlink(ctx_, link.id, "target"), IsOk());
  ASSERT_THAT(Touch(ctx_, link.id, kFirst, Stamps),
              IsOkAndHolds(AtimeTouch::kMoved));
  ASSERT_THAT(CachedReadlink(ctx_, link.id), IsOkAndHolds("target"));
  count.steps = 0;
  db_.set_observer(&count);
  EXPECT_THAT(Touch(ctx_, link.id, kSecond, Stamps),
              IsOkAndHolds(AtimeTouch::kNotDue));
  EXPECT_EQ(count.steps, 0);
  db_.set_observer(nullptr);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, link.id), IsOk());
  ASSERT_THAT(CachedReadlink(ctx_, link.id), IsOkAndHolds("target"));
  EXPECT_THAT(Touch(ctx_, link.id, kSecond, Stamps),
              IsOkAndHolds(AtimeTouch::kUnknownAttrs));
}

// Nor is the row of either read again where two are asked for in turn.
// No proof, and none was tried: that no statement runs is SQLite's to say, of
// which crux has none. What is kept of each is proved (harness_atimes_not_due).
TEST_F(MetadataCacheTest, TimesNotDueAreKeptOfRowsInTurn) {
  constexpr uint64_t kIno = 58;       // chosen
  constexpr uint64_t kOtherIno = 59;  // chosen
  constexpr struct timespec kFirst = {.tv_sec = kStxCtimeSeconds + 1,
                                      .tv_nsec = 0};
  constexpr struct timespec kSecond = {.tv_sec = kStxCtimeSeconds + 2,
                                       .tv_nsec = 0};
  ASSERT_OK_AND_ASSIGN(
      UpsertResult row,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h58"), Stx(kIno, S_IFDIR), 0,
                  StatOnDisk::kNotKnownToDiffer));
  ASSERT_OK_AND_ASSIGN(
      UpsertResult other,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h59"), Stx(kOtherIno, S_IFDIR),
                  0, StatOnDisk::kNotKnownToDiffer));
  for (InodeId id : {row.id, other.id}) {
    ASSERT_THAT(Touch(ctx_, id, kFirst, Stamps),
                IsOkAndHolds(AtimeTouch::kMoved));
  }
  for (InodeId id : {row.id, other.id}) {
    ASSERT_THAT(Touch(ctx_, id, kSecond, Stamps),
                IsOkAndHolds(AtimeTouch::kNotDue));
  }
  StepCount count;
  db_.set_observer(&count);
  for (InodeId id : {row.id, other.id}) {
    EXPECT_THAT(Touch(ctx_, id, kSecond, Stamps),
                IsOkAndHolds(AtimeTouch::kNotDue));
  }
  EXPECT_EQ(count.steps, 0);
  db_.set_observer(nullptr);
}

// What is remembered of one is not said of another, whose time is due.
TEST_F(MetadataCacheTest, AnotherRowsTimeIsAskedFor) {
  constexpr uint64_t kIno = 53;       // chosen
  constexpr uint64_t kOtherIno = 54;  // chosen
  constexpr struct timespec kFirst = {.tv_sec = kStxCtimeSeconds + 1,
                                      .tv_nsec = 0};
  constexpr struct timespec kSecond = {.tv_sec = kStxCtimeSeconds + 2,
                                       .tv_nsec = 0};
  ASSERT_OK_AND_ASSIGN(
      UpsertResult row,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h53"), Stx(kIno, S_IFDIR), 0,
                  StatOnDisk::kNotKnownToDiffer));
  ASSERT_OK_AND_ASSIGN(
      UpsertResult other,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h54"), Stx(kOtherIno, S_IFDIR),
                  0, StatOnDisk::kNotKnownToDiffer));
  ASSERT_THAT(Touch(ctx_, row.id, kFirst, Stamps),
              IsOkAndHolds(AtimeTouch::kMoved));
  ASSERT_THAT(Touch(ctx_, row.id, kSecond, Stamps),
              IsOkAndHolds(AtimeTouch::kNotDue));
  EXPECT_THAT(Touch(ctx_, other.id, kSecond, Stamps),
              IsOkAndHolds(AtimeTouch::kMoved));
}

// An access time at the end of what a filesystem can hold is not old, however
// often it is asked for.
TEST_F(MetadataCacheTest, ATimeAtTheEndOfTheRangeIsNotDue) {
  constexpr uint64_t kIno = 55;  // chosen
  constexpr struct timespec kNow = {.tv_sec = kStxCtimeSeconds + 1,
                                    .tv_nsec = 0};
  struct statx stx = Stx(kIno, S_IFDIR);
  stx.stx_atime.tv_sec = std::numeric_limits<int64_t>::max();
  ASSERT_OK_AND_ASSIGN(UpsertResult row,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h55"), stx, 0,
                                   StatOnDisk::kNotKnownToDiffer));
  for (int i = 0; i < 2; ++i) {
    EXPECT_THAT(Touch(ctx_, row.id, kNow, Stamps),
                IsOkAndHolds(AtimeTouch::kNotDue));
  }
}

// A time that is due, where the source takes none or cannot be asked.
TEST_F(MetadataCacheTest, ADueTimeThatTheSourceTakesNotIsNotRecorded) {
  constexpr uint64_t kIno = 51;  // chosen
  // After every time of Stx's.
  constexpr struct timespec kSoon = {.tv_sec = kStxCtimeSeconds + 1,
                                     .tv_nsec = 0};
  ASSERT_OK_AND_ASSIGN(
      UpsertResult row,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h51"), Stx(kIno, S_IFREG), 0,
                  StatOnDisk::kNotKnownToDiffer));
  EXPECT_THAT(Touch(ctx_, row.id, kSoon, [] { return false; }),
              IsOkAndHolds(AtimeTouch::kNotDue));
  EXPECT_THAT(Touch(ctx_, row.id, kSoon,
                    [] { return InternalErrorBuilder() << "no answer"; }),
              StatusIs(absl::StatusCode::kInternal));
  EXPECT_THAT(Touch(ctx_, row.id, kSoon, Stamps),
              IsOkAndHolds(AtimeTouch::kMoved));
}

// A time as seconds and nanoseconds.
struct SecondsAndNanoseconds {
  int64_t seconds;
  uint32_t nanoseconds;
};

struct RowTimes {
  SecondsAndNanoseconds atime;
  SecondsAndNanoseconds mtime;
  SecondsAndNanoseconds ctime;
};

// The result of a TouchAtime at `now` of a new row, numbered `ino`, with
// these times. A symlink's is the same after a read of its target.
absl::StatusOr<AtimeTouch> Touched(Context &ctx, uint64_t ino,
                                   const RowTimes &times, int64_t now) {
  constexpr mode_t kMode = S_IFREG | 0644;
  constexpr mode_t kLinkMode = S_IFLNK | 0777;
  struct statx stx = Stx(ino, kMode);
  stx.stx_atime = {.tv_sec = times.atime.seconds,
                   .tv_nsec = times.atime.nanoseconds,
                   .__reserved = 0};
  stx.stx_mtime = {.tv_sec = times.mtime.seconds,
                   .tv_nsec = times.mtime.nanoseconds,
                   .__reserved = 0};
  stx.stx_ctime = {.tv_sec = times.ctime.seconds,
                   .tv_nsec = times.ctime.nanoseconds,
                   .__reserved = 0};
  ASSIGN_OR_RETURN(
      UpsertResult row,
      UpsertInode(ctx, BeginFill(ctx), Handle(absl::StrCat("t", ino)), stx, 0,
                  StatOnDisk::kNotKnownToDiffer));
  struct timespec at = {.tv_sec = now, .tv_nsec = 0};
  absl::StatusOr<AtimeTouch> touched = Touch(ctx, row.id, at, Stamps);

  constexpr uint64_t kSymlinks = 1000;  // chosen: numbers of no other row
  stx.stx_ino = ino + kSymlinks;
  stx.stx_mode = kLinkMode;
  ASSIGN_OR_RETURN(
      UpsertResult link,
      UpsertInode(ctx, BeginFill(ctx), Handle(absl::StrCat("l", ino)), stx, 0,
                  StatOnDisk::kNotKnownToDiffer));
  RETURN_IF_ERROR(SetSymlink(ctx, link.id, "target"));
  RETURN_IF_ERROR(CachedReadlink(ctx, link.id).status());
  EXPECT_EQ(Touch(ctx, link.id, at, Stamps), touched);
  return touched;
}

// The relatime rule's edges (fs/inode.c relatime_need_update): an access
// time not after the modify time or the change time, to the nanosecond, or
// a day old to the second, is updated; one a nanosecond after both, or a
// second short of a day, is kept.
TEST_F(MetadataCacheTest, TouchAtimeUpdatesAtTheRelatimeEdges) {
  constexpr int64_t kBase = 1'700'000'000;
  constexpr int64_t kSecondsInADay = int64_t{24} * 60 * 60;
  constexpr uint32_t kNanos = 500;
  constexpr int64_t kSoon = kBase + 10;
  constexpr SecondsAndNanoseconds kLongAgo = {.seconds = kBase - 1000,
                                              .nanoseconds = 0};
  constexpr SecondsAndNanoseconds kAtime = {.seconds = kBase,
                                            .nanoseconds = kNanos};
  constexpr SecondsAndNanoseconds kSecondLater = {.seconds = kBase + 1,
                                                  .nanoseconds = 0};
  constexpr SecondsAndNanoseconds kNanosecondLater = {
      .seconds = kBase, .nanoseconds = kNanos + 1};
  // Equal to the modify time, to the nanosecond: not after it, updated; and
  // the same against the change time.
  EXPECT_THAT(
      Touched(ctx_, 100, {.atime = kAtime, .mtime = kAtime, .ctime = kLongAgo},
              kSoon),
      IsOkAndHolds(AtimeTouch::kMoved));
  EXPECT_THAT(
      Touched(ctx_, 101, {.atime = kAtime, .mtime = kLongAgo, .ctime = kAtime},
              kSoon),
      IsOkAndHolds(AtimeTouch::kMoved));
  // Before it: updated, by either.
  EXPECT_THAT(
      Touched(ctx_, 102,
              {.atime = kAtime, .mtime = kSecondLater, .ctime = kLongAgo},
              kSoon),
      IsOkAndHolds(AtimeTouch::kMoved));
  EXPECT_THAT(
      Touched(ctx_, 103,
              {.atime = kAtime, .mtime = kLongAgo, .ctime = kSecondLater},
              kSoon),
      IsOkAndHolds(AtimeTouch::kMoved));
  // The same second, a nanosecond after both: kept.
  EXPECT_THAT(
      Touched(ctx_, 104,
              {.atime = kNanosecondLater, .mtime = kAtime, .ctime = kAtime},
              kSoon),
      IsOkAndHolds(AtimeTouch::kNotDue));
  // Of a change in the tick of the listing itself: that is the time already
  // (atime_needs_update), and nothing is written.
  constexpr RowTimes kThisTick = {.atime = {.seconds = kSoon, .nanoseconds = 0},
                                  .mtime = {.seconds = kSoon, .nanoseconds = 0},
                                  .ctime = kLongAgo};
  EXPECT_THAT(Touched(ctx_, 107, kThisTick, kSoon),
              IsOkAndHolds(AtimeTouch::kNotDue));
  EXPECT_THAT(Touched(ctx_, 108, kThisTick, kSoon + 1),
              IsOkAndHolds(AtimeTouch::kMoved));
  // A second short of a day: kept; a day: updated.
  constexpr RowTimes kOld = {
      .atime = kAtime, .mtime = kLongAgo, .ctime = kLongAgo};
  EXPECT_THAT(Touched(ctx_, 105, kOld, kBase + kSecondsInADay - 1),
              IsOkAndHolds(AtimeTouch::kNotDue));
  EXPECT_THAT(Touched(ctx_, 106, kOld, kBase + kSecondsInADay),
              IsOkAndHolds(AtimeTouch::kMoved));
}

// A change may have a fine time, later than the coarse clock is in its tick: a
// listing after it is stamped from the fine clock, so not before it, nor before
// an earlier such stamp. A modify time in the future, which a program may set,
// changes nothing about it.
TEST_F(MetadataCacheTest, TouchAtimeIsNotBeforeTheLastChange) {
  constexpr int64_t kTick = 1'700'000'000;
  constexpr SecondsAndNanoseconds kBefore = {.seconds = kTick - 1,
                                             .nanoseconds = 0};
  constexpr SecondsAndNanoseconds kFine = {.seconds = kTick, .nanoseconds = 1};
  constexpr SecondsAndNanoseconds kFuture = {.seconds = kTick + 1,
                                             .nanoseconds = 0};
  absl::Time tick = absl::FromUnixSeconds(kTick);
  absl::Time listed = tick + absl::Nanoseconds(2);
  ctx_.fine_now = [listed] { return listed; };
  struct Case {
    RowTimes times;
    absl::Time stamp;
  };
  uint64_t ino = kRootIno;
  for (const Case &c :
       {Case{.times = {.atime = kBefore, .mtime = kFine, .ctime = kFine},
             .stamp = listed},
        Case{.times = {.atime = kFine, .mtime = kFine, .ctime = kFine},
             .stamp = listed},
        Case{.times = {.atime = kBefore, .mtime = kFuture, .ctime = kBefore},
             .stamp = tick}}) {
    ASSERT_THAT(Touched(ctx_, ++ino, c.times, kTick),
                IsOkAndHolds(AtimeTouch::kMoved));
    ASSERT_OK_AND_ASSIGN(sqlite3::Statement * row,
                         db_.Prepared("SELECT MAX(id) FROM inodes"));
    ASSERT_THAT(row->Step(), IsOkAndHolds(true));
    InodeId id = row->Column<int64_t>(0);
    ASSERT_THAT(row->Reset(), IsOk());
    ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, id));
    EXPECT_THAT(attr.times, Optional(Field(&StatxTimeSet::atime, c.stamp)));
  }
}

// Without that clock it has no time to record.
TEST_F(MetadataCacheTest, TouchAtimeWithoutTheFineClockFails) {
  ctx_.fine_now = [] { return ClockReading::Failed(EPERM); };
  EXPECT_THAT(Touched(ctx_, kRootIno + 1,
                      {.atime = {.seconds = 1, .nanoseconds = 0},
                       .mtime = {.seconds = 2, .nanoseconds = 0},
                       .ctime = {.seconds = 2, .nanoseconds = 0}},
                      /*now=*/1),
              StatusIs(absl::StatusCode::kPermissionDenied));
}

// A boundary stub's row holds its root's device number, size and block
// count as the statx gave them (ReadSubvolumeRow), as an inode row does.
TEST_F(MetadataCacheTest, ASubvolumeRowKeepsItsRootsDeviceSizeAndBlocks) {
  constexpr uint64_t kDirIno = 40;
  constexpr uint64_t kSubvolumeRootIno = 2;
  constexpr int64_t kSeed = 5;
  constexpr mode_t kMode = S_IFDIR | 0751;
  constexpr uint64_t kTreeId = 300;
  ASSERT_OK_AND_ASSIGN(InodeId dir, MakeDir(kRootInode, "dir", kDirIno));
  ASSERT_OK_AND_ASSIGN(
      InodeId mp,
      SetRefused(ctx_, dir, "mp", Stx(kSubvolumeRootIno, kMode, kSeed),
                 Sub(kTreeId)));
  ASSERT_OK_AND_ASSIGN(SubvolumeRow row, GetSubvolume(ctx_, mp));
  EXPECT_EQ(row.attr.st.st_rdev, makedev(kStxRdevMajor, kStxRdevMinor + kSeed));
  EXPECT_EQ(row.attr.st.st_size, int64_t{kStxSize} + kSeed);
  EXPECT_EQ(row.attr.st.st_blocks, int64_t{kStxBlocks} + kSeed);
}

// Review L5: the startup sweep after a crash deletes non-directory rows
// with no link and no name, and nothing else.
TEST_F(MetadataCacheTest, ForgetUnnamedRowsKeepsNamedLinkedAndDirectories) {
  auto make = [&](uint64_t ino, mode_t mode, int64_t nlink) {
    return UpsertInode(ctx_, BeginFill(ctx_), Handle(absl::StrCat("u", ino)),
                       Stx(ino, mode, nlink - int64_t{kStxLinks}), 0,
                       StatOnDisk::kNotKnownToDiffer);
  };
  ASSERT_OK_AND_ASSIGN(UpsertResult unnamed, make(60, S_IFREG | 0644, 0));
  ASSERT_OK_AND_ASSIGN(UpsertResult named0, make(61, S_IFREG | 0644, 0));
  ASSERT_OK_AND_ASSIGN(UpsertResult linked, make(62, S_IFREG | 0644, 1));
  ASSERT_OK_AND_ASSIGN(UpsertResult dir0, make(63, S_IFDIR | 0755, 0));
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "named0", named0.id), IsOk());
  ASSERT_THAT(ForgetUnnamedRows(ctx_), IsOkAndHolds(1));
  EXPECT_THAT(GetAttr(ctx_, unnamed.id), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(GetAttr(ctx_, named0.id), IsOk());
  EXPECT_THAT(GetAttr(ctx_, linked.id), IsOk());
  EXPECT_THAT(GetAttr(ctx_, dir0.id), IsOk());
  EXPECT_THAT(GetAttr(ctx_, kRootInode), IsOk());
}

// The sweep runs at every start (step 12.4b), so it must not read the
// whole inodes table: its DELETE, as SQLite plans it, searches the partial
// index inodes_unlinked (WHERE nlink = 0; a partial index is used only for
// a query with its predicate literally). The statement is caught as
// ForgetUnnamedRows runs it (sqlite3_trace_v2), so the plan is of the SQL
// the code has.
TEST_F(MetadataCacheTest, ForgetUnnamedRowsSearchesTheUnlinkedIndex) {
  std::vector<std::string> statements;
  ASSERT_EQ(sqlite3_trace_v2(
                db_.Get(), SQLITE_TRACE_STMT,
                [](unsigned, void *out, void *stmt, void *) -> int {
                  static_cast<std::vector<std::string> *>(out)->push_back(
                      sqlite3_sql(static_cast<sqlite3_stmt *>(stmt)));
                  return 0;
                },
                &statements),
            SQLITE_OK);
  ASSERT_THAT(ForgetUnnamedRows(ctx_), IsOk());
  ASSERT_EQ(sqlite3_trace_v2(db_.Get(), 0, nullptr, nullptr), SQLITE_OK);
  std::string sweep;
  for (const std::string &sql : statements) {
    if (sql.starts_with("DELETE FROM inodes")) sweep = sql;
  }
  ASSERT_FALSE(sweep.empty());
  ASSERT_OK_AND_ASSIGN(
      sqlite3::Statement * plan,
      db_.Prepared(absl::StrCat("EXPLAIN QUERY PLAN ", sweep)));
  std::vector<std::string> details;
  ASSERT_THAT(plan->ForEachRow([&](sqlite3::Statement &row) {
    details.push_back(row.Column<std::string>(3));
    return absl::OkStatus();
  }),
              IsOk());
  EXPECT_THAT(details, ::testing::Contains(
                           ::testing::HasSubstr("USING INDEX inodes_unlinked")))
      << ::testing::PrintToString(details);
}

// The names a phase 1 reports forgotten are its own: a vector given again
// for another phase 1 holds that one's names, not both.
TEST_F(MetadataCacheTest, APhase1ReportsOnlyTheNamesItForgot) {
  AssertMayWaitForDisk();
  constexpr uint64_t kIno = 73;
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(kIno));
  std::string_view changed[] = {"user.a"};
  std::vector<std::string_view> forgotten;
  for (int change = 0; change < 2; ++change) {
    ASSERT_OK_AND_ASSIGN(
        Mutation mutation,
        BeginAttrChange(
            ctx_, f.id,
            SideEffectXattrs{
                .changed = changed, .removed = {}, .forgotten = &forgotten}));
    mutation.End();
    EXPECT_THAT(forgotten, ::testing::ElementsAre("user.a")) << change;
  }
}

// Phase 1 of a change that can only remove an xattr reads that name's
// record; a read that fails (here a row of a state the schema forbids,
// which GetXattr refuses) fails the phase 1 whole, BeginAttrChange's and
// BeginAtimeSet's alike, recording nothing (no dirty row).
TEST_F(MetadataCacheTest, APhase1WhoseRemovedXattrCannotBeReadFails) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(UpsertResult g, Make(72));
  ASSERT_THAT(ForgetXattr(ctx_, g.id, "security.capability"), IsOk());
  ASSERT_THAT(db_.Exec("PRAGMA ignore_check_constraints = 1"), IsOk());
  ASSERT_THAT(db_.Exec("UPDATE xattrs SET state = 'bogus'"), IsOk());
  ASSERT_THAT(db_.Exec("PRAGMA ignore_check_constraints = 0"), IsOk());
  std::string_view removed[] = {"security.capability"};
  EXPECT_THAT(
      BeginAttrChange(ctx_, g.id,
                      SideEffectXattrs{.changed = {}, .removed = removed}),
      StatusIs(absl::StatusCode::kInternal));
  EXPECT_THAT(
      BeginAtimeSet(ctx_, g.id,
                    SideEffectXattrs{.changed = {}, .removed = removed}),
      StatusIs(absl::StatusCode::kInternal));
  EXPECT_THAT(ListDirty(ctx_),
              IsOkAndHolds(::testing::Not(::testing::Contains(g.id))));
}

// ... and a forget that the database refuses (a constraint's ABORT: the
// cache's FAILED_PRECONDITION) fails it too.
TEST_F(MetadataCacheTest, APhase1WhoseForgetIsRefusedFails) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(UpsertResult g, Make(73));
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER no_unknown BEFORE INSERT ON "
                       "xattrs WHEN NEW.state = 'unknown' "
                       "BEGIN SELECT RAISE(ABORT, 'cache full'); END"),
              IsOk());
  std::string_view removed[] = {"security.capability"};
  EXPECT_THAT(
      BeginAttrChange(ctx_, g.id,
                      SideEffectXattrs{.changed = {}, .removed = removed}),
      StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_THAT(
      BeginAtimeSet(ctx_, g.id,
                    SideEffectXattrs{.changed = {}, .removed = removed}),
      StatusIs(absl::StatusCode::kFailedPrecondition));
  ASSERT_THAT(db_.Exec("DROP TRIGGER no_unknown"), IsOk());
  EXPECT_THAT(ListDirty(ctx_),
              IsOkAndHolds(::testing::Not(::testing::Contains(g.id))));
}

TEST_F(MetadataCacheTest, FuseGenerations) {
  EXPECT_THAT(GetGeneration(ctx_, kRootInode), IsOkAndHolds(0u));
  constexpr uint64_t kFirst = 100;
  constexpr uint64_t kDraws = 100;
  // Random, so 100 draws of 32 bits collide with probability ~1e-6.
  absl::flat_hash_set<uint32_t> gens;
  for (uint64_t ino = kFirst; ino < kFirst + kDraws; ++ino) {
    ASSERT_OK_AND_ASSIGN(UpsertResult r, Make(ino));
    EXPECT_NE(r.fuse_gen, 0u);
    EXPECT_THAT(GetGeneration(ctx_, r.id), IsOkAndHolds(r.fuse_gen));
    EXPECT_TRUE(gens.insert(r.fuse_gen).second)
        << "generation " << r.fuse_gen << " drawn twice";
  }
  EXPECT_THAT(GetGeneration(ctx_, 999), StatusIs(absl::StatusCode::kNotFound));
}

// The point of random generations: a power loss can roll back recent
// inserts and let AUTOINCREMENT hand the same id out again, but the reused
// id gets a fresh generation, so an old (id, generation) handle is stale
// instead of resolving to the new object.
TEST_F(MetadataCacheTest, ReusedIdAfterRollbackGetsNewGeneration) {
  UpsertResult before;
  absl::Status rolled_back = db_.Transaction([&]() -> absl::Status {
    ASSIGN_OR_RETURN(before, Make(100));
    return absl::AbortedError("simulated loss of the tail of the WAL");
  });
  ASSERT_THAT(rolled_back, StatusIs(absl::StatusCode::kAborted));
  ASSERT_OK_AND_ASSIGN(UpsertResult after, Make(101));
  EXPECT_EQ(after.id, before.id);
  EXPECT_NE(after.fuse_gen, before.fuse_gen);
}

TEST_F(MetadataCacheTest, UpsertRootUpdatesInPlace) {
  ASSERT_OK_AND_ASSIGN(int64_t before, CountRows(db_, "inodes"));
  ASSERT_THAT(UpsertRoot(ctx_, BeginFill(ctx_), Handle("root", 3),
                         Stx(kRootIno, S_IFDIR | 0755), 7),
              IsOk());
  EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(before));
  EXPECT_THAT(GetGeneration(ctx_, kRootInode), IsOkAndHolds(0u));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, kRootInode));
  EXPECT_TRUE(attr.valid);
  EXPECT_EQ(attr.backing_gen, 7u);
  EXPECT_EQ(attr.st.st_mode, S_IFDIR | 0755);
  EXPECT_THAT(GetHandle(ctx_, kRootInode), IsOkAndHolds(Handle("root", 3)));
}

TEST_F(MetadataCacheTest, GetAttrRoundTripsEveryField) {
  // Fresh root: no attributes yet.
  ASSERT_OK_AND_ASSIGN(CachedAttr root, GetAttr(ctx_, kRootInode));
  EXPECT_FALSE(root.valid);
  EXPECT_EQ(root.fuse_gen, 0u);
  EXPECT_EQ(root.st.st_ino, kRootIno);

  constexpr uint64_t kIno = 77;
  constexpr mode_t kMode = S_IFCHR | 0600;
  constexpr int64_t kSeed = 9;
  struct statx stx = Stx(kIno, kMode, kSeed);
  ASSERT_OK_AND_ASSIGN(UpsertResult r,
                       UpsertInode(ctx_, BeginFill(ctx_), Handle("h"), stx, 12,
                                   StatOnDisk::kNotKnownToDiffer));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, r.id));
  EXPECT_TRUE(attr.valid);
  EXPECT_EQ(attr.fuse_gen, r.fuse_gen);
  EXPECT_EQ(attr.backing_ino, kIno);
  EXPECT_EQ(attr.backing_gen, 12u);
  ASSERT_OK_AND_ASSIGN(struct stat replied, StatOf(attr));
  EXPECT_EQ(replied.st_dev, 0u);
  EXPECT_EQ(attr.st.st_ino, kIno);
  EXPECT_EQ(attr.st.st_mode, kMode);
  EXPECT_EQ(attr.st.st_nlink, stx.stx_nlink);
  EXPECT_EQ(attr.st.st_uid, stx.stx_uid);
  EXPECT_EQ(attr.st.st_gid, stx.stx_gid);
  EXPECT_EQ(attr.st.st_rdev, makedev(kStxRdevMajor, kStxRdevMinor + kSeed));
  EXPECT_EQ(static_cast<uint64_t>(attr.st.st_size), stx.stx_size);
  EXPECT_EQ(static_cast<uint64_t>(attr.st.st_blocks), stx.stx_blocks);
  EXPECT_EQ(attr.st.st_blksize, kStxBlockSize);
  EXPECT_THAT(attr.times, Optional(TimesOf(stx)));
  EXPECT_THAT(attr.btime, Optional(Eq(TimeAt(kStxBtimeSeconds - int64_t{kIno},
                                             kStxBtimeNanoseconds))));

  ASSERT_THAT(MarkAttrsUnknown(ctx_, r.id), IsOk());
  EXPECT_THAT(GetAttr(ctx_, r.id),
              IsOkAndHolds(::testing::Field(&CachedAttr::valid, false)));
  ASSERT_THAT(UpdateAttr(ctx_, r.id, Stx(kIno, S_IFCHR | 0644, 1)), IsOk());
  ASSERT_OK_AND_ASSIGN(attr, GetAttr(ctx_, r.id));
  EXPECT_TRUE(attr.valid);
  EXPECT_EQ(attr.st.st_mode, S_IFCHR | 0644);
  EXPECT_EQ(attr.st.st_uid, kStxUid + 1);

  EXPECT_THAT(MarkAttrsUnknown(ctx_, 999),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(UpdateAttr(ctx_, 999, stx),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(GetAttr(ctx_, 999), StatusIs(absl::StatusCode::kNotFound));
}

// The attributes WithStatx takes from a statx (what a fill does to a cached
// row): each field from its own, the device number's major and minor in the
// right order (a device node, whose two halves differ), and what the statx
// does not carry kept.
TEST_F(MetadataCacheTest, WithStatxTakesEachAttributeFromItsOwnField) {
  constexpr uint64_t kIno = 41;
  CachedAttr old;
  old.st.st_ino = kIno;
  old.backing_ino = kIno;
  const struct statx stx = Stx(77, S_IFBLK | 0640, 4);
  ReplyAttr reply = WithStatx(old, stx);
  EXPECT_THAT(reply.raw_times, Eq(std::nullopt));
  const CachedAttr &attr = reply.attr;
  EXPECT_THAT(attr.st.st_rdev, makedev(8, 21))
      << "major " << major(attr.st.st_rdev) << ", minor "
      << minor(attr.st.st_rdev);
  EXPECT_EQ(attr.st.st_mode, S_IFBLK | 0640u);
  EXPECT_EQ(attr.st.st_nlink, 7u);
  EXPECT_EQ(attr.st.st_uid, 1004u);
  EXPECT_EQ(attr.st.st_gid, 2004u);
  EXPECT_EQ(static_cast<uint64_t>(attr.st.st_size), stx.stx_size);
  EXPECT_EQ(static_cast<uint64_t>(attr.st.st_blocks), stx.stx_blocks);
  EXPECT_EQ(attr.st.st_blksize, kStxBlockSize);
  EXPECT_THAT(attr.times, Optional(TimesOf(stx)));
  EXPECT_THAT(
      attr.btime,
      Optional(Eq(TimeAt(kStxBtimeSeconds - 77, kStxBtimeNanoseconds))));
  EXPECT_EQ(attr.st.st_ino, 41u) << "the statx does not carry the nodeid";
  EXPECT_EQ(attr.backing_ino, 41u);
}

// What is replied is what is recorded, and what a record that failed would have
// left: WithStatx over a row and a statx is the row that UpdateAttr makes of
// them, for each type of object, and an access time that is earlier than the
// row's, the same and later, by a second and by a nanosecond; also after the
// row's was dropped (an access time set).
TEST_F(MetadataCacheTest, WithStatxIsTheRowThatUpdateAttrMakes) {
  constexpr int64_t kNewSeed = 9;
  constexpr uint64_t kPastTheRoots = 1000;
  uint64_t ino = kPastTheRoots;
  for (mode_t type : std::to_array<mode_t>(
           {S_IFREG, S_IFDIR, S_IFLNK, S_IFCHR, S_IFIFO, S_IFSOCK})) {
    for (int64_t sec : {-1, 0, 1}) {
      for (int64_t nsec : {-1, 0, 1}) {
        for (bool dropped : {false, true}) {
          ++ino;
          SCOPED_TRACE(absl::StrFormat("type %o, %d s %d ns, dropped %d", type,
                                       sec, nsec, dropped));
          ASSERT_OK_AND_ASSIGN(UpsertResult made, Make(ino, type));
          ASSERT_THAT(MarkAttrsUnknown(ctx_, made.id), IsOk());
          if (dropped) ASSERT_THAT(DropAtimeStamp(ctx_, made.id), IsOk());
          ASSERT_OK_AND_ASSIGN(CachedAttr row, GetAttr(ctx_, made.id));
          struct statx old = Stx(ino, type);
          struct statx stx = Stx(ino, type, kNewSeed);
          stx.stx_atime = old.stx_atime;
          stx.stx_atime.tv_sec += sec;
          stx.stx_atime.tv_nsec += static_cast<uint32_t>(nsec);
          CachedAttr replied = WithStatx(row, stx).attr;
          ASSERT_THAT(UpdateAttr(ctx_, made.id, stx), IsOk());
          ASSERT_OK_AND_ASSIGN(CachedAttr recorded, GetAttr(ctx_, made.id));
          EXPECT_THAT(replied.times, Eq(recorded.times));
          EXPECT_TRUE(SameAttrs(recorded, stx));
        }
      }
    }
  }
}

// The same of an object that may be below a mountpoint name, where the
// backing's access time stands though the row's is later.
TEST_F(MetadataCacheTest, WithStatxKeepsNoAccessTimeOfWhatMayBeBelow) {
  constexpr uint64_t kInode = 1000;
  ASSERT_OK_AND_ASSIGN(UpsertResult made, Make(kInode, S_IFDIR));
  ASSERT_THAT(ForgetSide(ctx_, made.id), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr row, GetAttr(ctx_, made.id));
  struct statx stx = Stx(kInode, S_IFDIR);
  --stx.stx_atime.tv_sec;
  CachedAttr replied = WithStatx(row, stx).attr;
  ASSERT_THAT(UpdateAttr(ctx_, made.id, stx), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr recorded, GetAttr(ctx_, made.id));
  EXPECT_THAT(replied.times, Optional(TimesOf(stx)));
  EXPECT_THAT(recorded.times, Eq(replied.times));
}

TEST_F(MetadataCacheTest, Symlinks) {
  ASSERT_OK_AND_ASSIGN(UpsertResult l, Make(50, S_IFLNK | 0777));
  EXPECT_THAT(CachedReadlink(ctx_, l.id),
              StatusIs(absl::StatusCode::kNotFound));
  ASSERT_THAT(SetSymlink(ctx_, l.id, "../a"), IsOk());
  EXPECT_THAT(CachedReadlink(ctx_, l.id), IsOkAndHolds("../a"));
  ASSERT_THAT(SetSymlink(ctx_, l.id, "/b"), IsOk());
  EXPECT_THAT(CachedReadlink(ctx_, l.id), IsOkAndHolds("/b"));
  EXPECT_THAT(SetSymlink(ctx_, 999, "x"),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(MetadataCacheTest, Handles) {
  ASSERT_THAT(db_.Exec("UPDATE inodes SET handle = NULL WHERE id = 1"), IsOk());
  EXPECT_THAT(GetHandle(ctx_, kRootInode),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(GetHandle(ctx_, 999), StatusIs(absl::StatusCode::kNotFound));
  std::string bytes = {'\x00', '\x01', '\xfe'};
  ASSERT_OK_AND_ASSIGN(
      UpsertResult r,
      UpsertInode(ctx_, BeginFill(ctx_), Handle(bytes, 0x81), Stx(60, S_IFREG),
                  0, StatOnDisk::kNotKnownToDiffer));
  EXPECT_THAT(GetHandle(ctx_, r.id), IsOkAndHolds(Handle(bytes, 0x81)));
}

// One read of a row gives what GetAttr and GetHandle give it, with their
// errors: no row, then no handle.
TEST_F(MetadataCacheTest, AttrAndHandleIsWhatGetAttrAndGetHandleGive) {
  constexpr ino_t kBackingIno = 61;
  constexpr InodeId kNoSuchInode = 999;
  ASSERT_THAT(db_.Exec("UPDATE inodes SET handle = NULL WHERE id = 1"), IsOk());
  EXPECT_THAT(GetAttrAndHandle(ctx_, kRootInode),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(GetAttrAndHandle(ctx_, kNoSuchInode),
              StatusIs(absl::StatusCode::kNotFound));
  ASSERT_OK_AND_ASSIGN(
      UpsertResult r,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h61"),
                  Stx(kBackingIno, S_IFREG), 0, StatOnDisk::kNotKnownToDiffer));
  ASSERT_OK_AND_ASSIGN(AttrAndHandle both, GetAttrAndHandle(ctx_, r.id));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, r.id));
  EXPECT_EQ(both.attr.valid, attr.valid);
  EXPECT_EQ(both.attr.fuse_gen, attr.fuse_gen);
  EXPECT_EQ(both.attr.backing_ino, attr.backing_ino);
  EXPECT_EQ(both.attr.backing_gen, attr.backing_gen);
  EXPECT_EQ(both.attr.st.st_mode, attr.st.st_mode);
  EXPECT_EQ(both.attr.times.has_value(), attr.times.has_value());
  EXPECT_EQ(both.handle, Handle("h61"));
}

TEST_F(MetadataCacheTest, ParentOf) {
  EXPECT_THAT(CachedParentOf(ctx_, kRootInode),
              IsOkAndHolds(Optional(kRootInode)));
  ASSERT_OK_AND_ASSIGN(InodeId a, MakeDir(kRootInode, "a", 20));
  ASSERT_OK_AND_ASSIGN(InodeId b, MakeDir(a, "b", 21));
  EXPECT_THAT(CachedParentOf(ctx_, a), IsOkAndHolds(Optional(kRootInode)));
  EXPECT_THAT(CachedParentOf(ctx_, b), IsOkAndHolds(Optional(a)));
  ASSERT_THAT(MarkUnknown(ctx_, a, std::vector<std::string>{"b"}), IsOk());
  EXPECT_THAT(CachedParentOf(ctx_, b), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(CachedParentOf(ctx_, 999), StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(MetadataCacheTest, XattrGetSetIndividualValue) {
  ASSERT_OK_AND_ASSIGN(UpsertResult r, Make(70));
  EXPECT_THAT(ListXattrs(ctx_, r.id), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(GetXattr(ctx_, r.id, "user.a"), IsOkAndHolds(std::nullopt));

  // An individually cached value is served even while the set is incomplete.
  ASSERT_THAT(CachedSetXattr(ctx_, r.id, "user.a", "1"), IsOk());
  EXPECT_THAT(GetXattr(ctx_, r.id, "user.a"),
              IsOkAndHolds(Optional(std::string("1"))));
  EXPECT_THAT(ListXattrs(ctx_, r.id), IsOkAndHolds(std::nullopt));
}

// Calls `read` under every limit on SQLite's memory, from none left to enough
// for some copies of the `bytes` it reads. SQLite copies a blob to read it as
// text, and says that it had no memory for that only at the statement's next
// step or its reset: the read must fail, with ENOMEM, or answer as it does
// with no limit.
template <typename T>
void ReadsRightOrNotAtAll(size_t bytes,
                          absl::FunctionRef<absl::StatusOr<T>()> read) {
  constexpr int64_t kLimitStep = 512;
  constexpr int64_t kMostCopies = 5;
  ASSERT_OK_AND_ASSIGN(T right, read());
  absl::Cleanup no_limit = [] { sqlite3_hard_heap_limit64(0); };
  int refused = 0;
  int answered = 0;
  int64_t used = sqlite3_memory_used();
  int64_t enough = used + (kMostCopies * static_cast<int64_t>(bytes));
  for (int64_t limit = used; limit <= enough; limit += kLimitStep) {
    sqlite3_hard_heap_limit64(limit);
    absl::StatusOr<T> got = read();
    if (got.ok()) {
      ++answered;
      EXPECT_TRUE(*got == right)
          << "a wrong answer with " << limit - used << " bytes left";
    } else {
      ++refused;
      EXPECT_EQ(StatusToErrno(got.status()), ENOMEM) << got.status();
    }
  }
  EXPECT_GT(refused, 0);
  EXPECT_GT(answered, 0);
}

TEST_F(MetadataCacheTest, AnXattrSqliteHasNoMemoryForIsNotEmpty) {
  constexpr uint64_t kSomeIno = 70;
  constexpr size_t kValueBytes = 32768;
  ASSERT_OK_AND_ASSIGN(UpsertResult file, Make(kSomeIno));
  std::string value(kValueBytes, 'v');
  ASSERT_THAT(CachedSetXattr(ctx_, file.id, "user.a", value), IsOk());
  ASSERT_THAT(GetXattr(ctx_, file.id, "user.a"), IsOkAndHolds(Optional(value)));
  ReadsRightOrNotAtAll<std::optional<std::string>>(
      kValueBytes, [&] { return GetXattr(ctx_, file.id, "user.a"); });
}

// SQLite rolls a transaction back whole at the reset of a statement that had no
// memory. Phase 1 reads the xattrs a change can remove inside its transaction,
// and writes afterwards: with no such value it must record nothing, not what
// comes after the read alone.
TEST_F(MetadataCacheTest, APhase1WithNoMemoryForAnXattrRecordsNothing) {
  AssertMayWaitForDisk();
  constexpr uint64_t kSomeIno = 70;
  // Longer than any real capability, so that its copy is the most that phase 1
  // asks for: with room for the rest, there is a limit that refuses it alone.
  constexpr size_t kValueBytes = 32768;
  constexpr int64_t kLimitStep = 512;
  constexpr int64_t kEnough = 262144;
  ASSERT_OK_AND_ASSIGN(UpsertResult file, Make(kSomeIno));
  std::string value(kValueBytes, 'v');
  ASSERT_THAT(CachedSetXattr(ctx_, file.id, "security.capability", value),
              IsOk());
  std::string_view removed[] = {"security.capability"};
  SideEffectXattrs xattrs = {.changed = {}, .removed = removed};
  int refused = 0;
  int64_t used = sqlite3_memory_used();
  bool changed = false;
  for (int64_t left = 0; left <= kEnough && !changed; left += kLimitStep) {
    sqlite3_hard_heap_limit64(used + left);
    absl::Status begun = BeginAttrChange(ctx_, file.id, xattrs).status();
    sqlite3_hard_heap_limit64(0);
    changed = begun.ok();
    if (changed) continue;
    ++refused;
    SCOPED_TRACE(absl::StrCat(left, " bytes left: ", begun.ToString()));
    EXPECT_EQ(StatusToErrno(begun), ENOMEM);
    ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, file.id));
    ASSERT_TRUE(attr.valid);
    ASSERT_THAT(GetXattr(ctx_, file.id, "security.capability"),
                IsOkAndHolds(Optional(value)));
    ASSERT_THAT(IsDirty(ctx_, file.id), IsOkAndHolds(false));
  }
  EXPECT_TRUE(changed);
  EXPECT_GT(refused, 0);
}

TEST_F(MetadataCacheTest, ASymlinkTargetSqliteHasNoMemoryForIsNotEmpty) {
  constexpr uint64_t kSomeIno = 70;
  constexpr size_t kTargetBytes = 4095;
  ASSERT_OK_AND_ASSIGN(UpsertResult link, Make(kSomeIno, S_IFLNK | 0777));
  std::string target(kTargetBytes, 't');
  ASSERT_THAT(SetSymlink(ctx_, link.id, target), IsOk());
  ASSERT_THAT(CachedReadlink(ctx_, link.id), IsOkAndHolds(target));
  ReadsRightOrNotAtAll<std::string>(
      kTargetBytes, [&] { return CachedReadlink(ctx_, link.id); });
}

// A name read as empty would show that an object is gone which is not
// (CheckNameHoldsAnother in backing.cc). This one is longer than any real
// name: SQLite takes up to 1200 bytes from memory that the connection has set
// aside (its lookaside) while there is any, which no limit takes away.
TEST_F(MetadataCacheTest, ANameSqliteHasNoMemoryForIsNotEmpty) {
  constexpr uint64_t kSomeIno = 70;
  constexpr size_t kNameBytes = 4096;
  ASSERT_OK_AND_ASSIGN(UpsertResult file, Make(kSomeIno));
  std::string name(kNameBytes, 'n');
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, name, file.id), IsOk());
  auto read = [&]() -> absl::StatusOr<std::string> {
    ASSIGN_OR_RETURN(std::optional<NamedIn> named, PresentName(ctx_, file.id));
    return named.has_value() ? named->name : "(none)";
  };
  ASSERT_THAT(read(), IsOkAndHolds(name));
  ReadsRightOrNotAtAll<std::string>(kNameBytes, read);
}

// The statement is prepared by the first read, so what fails after the DROP is
// its step.
TEST_F(MetadataCacheTest, ANumberThatCannotBeReadIsAnError) {
  EXPECT_THAT(GetSubvolumeRowsDropped(ctx_), IsOkAndHolds(0));
  ASSERT_THAT(db_.Exec("DELETE FROM cache_state"), IsOk());
  EXPECT_THAT(GetSubvolumeRowsDropped(ctx_),
              StatusIs(absl::StatusCode::kInternal, HasSubstr("no row: ")));
  ASSERT_THAT(db_.Exec("DROP TABLE cache_state"), IsOk());
  EXPECT_THAT(GetSubvolumeRowsDropped(ctx_), Not(IsOk()));
}

// A start that cannot record on which boot the cache was made must not go on.
// No proof: it is what SQLite says of a column or a row that is not there.
// Tried: //tools/parser_proof:start_run_* prove what StartRun makes of the
// error, over a stub of this function.
TEST_F(MetadataCacheTest, ABootThatCannotBeRecordedIsAnError) {
  // First: a statement that was prepared once is not prepared again.
  ASSERT_THAT(db_.Exec("ALTER TABLE cache_state "
                       "RENAME COLUMN made_on_boot TO taken"),
              IsOk());
  EXPECT_THAT(SetMadeOnBoot(db_, "boot"), Not(IsOk()));
  ASSERT_THAT(db_.Exec("ALTER TABLE cache_state "
                       "RENAME COLUMN taken TO made_on_boot"),
              IsOk());
  ASSERT_THAT(db_.Exec("DELETE FROM cache_state"), IsOk());
  EXPECT_THAT(
      SetMadeOnBoot(db_, "boot"),
      StatusIs(absl::StatusCode::kInternal, HasSubstr("row is missing")));
}

// A start that cannot record or forget the mapping must not go on as if it had.
TEST_F(MetadataCacheTest, AnIdMapThatCannotBeRecordedIsAnError) {
  ASSERT_THAT(db_.Exec("ALTER TABLE cache_state "
                       "RENAME COLUMN source_id_map TO taken"),
              IsOk());
  EXPECT_THAT(SetSourceIdMap(db_, ""), Not(IsOk()));
  EXPECT_THAT(ForgetSourceIdMap(db_), Not(IsOk()));
  ASSERT_THAT(db_.Exec("ALTER TABLE cache_state "
                       "RENAME COLUMN taken TO source_id_map"),
              IsOk());
  ASSERT_THAT(db_.Exec("DELETE FROM cache_state"), IsOk());
  EXPECT_THAT(SetSourceIdMap(db_, ""), StatusIs(absl::StatusCode::kInternal,
                                                HasSubstr("row is missing")));
  EXPECT_THAT(ForgetSourceIdMap(db_), StatusIs(absl::StatusCode::kInternal,
                                               HasSubstr("row is missing")));
}

TEST_F(MetadataCacheTest, XattrReplaceMakesSetComplete) {
  ASSERT_OK_AND_ASSIGN(UpsertResult r, Make(70));
  std::string binary("\x00\xff", 2);
  std::vector<std::pair<std::string, std::string>> all = {{"user.b", "2"},
                                                          {"user.c", binary}};
  ASSERT_THAT(ReplaceXattrs(ctx_, r.id, all), IsOk());
  EXPECT_THAT(ListXattrs(ctx_, r.id),
              IsOkAndHolds(Optional(ElementsAre("user.b", "user.c"))));
  EXPECT_THAT(GetXattr(ctx_, r.id, "user.c"), IsOkAndHolds(Optional(binary)));
  // Complete, so an absent name is known not to exist.
  EXPECT_THAT(GetXattr(ctx_, r.id, "user.a"),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(MetadataCacheTest, XattrSetAndRemoveKeepSetComplete) {
  ASSERT_OK_AND_ASSIGN(UpsertResult r, Make(70));
  std::string binary("\x00\xff", 2);
  std::vector<std::pair<std::string, std::string>> all = {{"user.b", "2"},
                                                          {"user.c", binary}};
  ASSERT_THAT(ReplaceXattrs(ctx_, r.id, all), IsOk());

  ASSERT_THAT(CachedSetXattr(ctx_, r.id, "user.b", "22"), IsOk());
  ASSERT_THAT(CachedSetXattr(ctx_, r.id, "user.d", "4"), IsOk());
  EXPECT_THAT(GetXattr(ctx_, r.id, "user.b"),
              IsOkAndHolds(Optional(std::string("22"))));
  ASSERT_THAT(CachedRemoveXattr(ctx_, r.id, "user.c"), IsOk());
  ASSERT_THAT(CachedRemoveXattr(ctx_, r.id, "user.zz"), IsOk());
  EXPECT_THAT(ListXattrs(ctx_, r.id),
              IsOkAndHolds(Optional(ElementsAre("user.b", "user.d"))));
  EXPECT_THAT(GetXattr(ctx_, r.id, "user.c"),
              StatusIs(absl::StatusCode::kNotFound));
}

TEST_F(MetadataCacheTest, XattrMarkUnknownClearsCache) {
  ASSERT_OK_AND_ASSIGN(UpsertResult r, Make(70));
  std::vector<std::pair<std::string, std::string>> all = {{"user.b", "2"}};
  ASSERT_THAT(ReplaceXattrs(ctx_, r.id, all), IsOk());

  ASSERT_THAT(MarkXattrsUnknown(ctx_, r.id), IsOk());
  EXPECT_THAT(ListXattrs(ctx_, r.id), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(GetXattr(ctx_, r.id, "user.b"), IsOkAndHolds(std::nullopt));
}

TEST_F(MetadataCacheTest, XattrEmptySetIsComplete) {
  ASSERT_OK_AND_ASSIGN(UpsertResult r, Make(70));
  ASSERT_THAT(ReplaceXattrs(ctx_, r.id, {}), IsOk());
  EXPECT_THAT(ListXattrs(ctx_, r.id),
              IsOkAndHolds(Optional(::testing::IsEmpty())));
}

// Row F3014 (review F1): a written file's present capability, recorded
// unknown and marked the record's own (RecordXattrSet), leaves the set recorded
// whole; a mutation's phase 1 forgets a name with no value, which does not.
TEST_F(MetadataCacheTest, XattrsRecordedWholeTellsTheRecordsUnknown) {
  EXPECT_THAT(XattrsRecordedWhole(ctx_, 999), IsOkAndHolds(false)) << "no row";
  ASSERT_OK_AND_ASSIGN(UpsertResult r, Make(72));
  EXPECT_THAT(XattrsRecordedWhole(ctx_, r.id), IsOkAndHolds(false))
      << "an incomplete set";
  WrittenFiles written;
  written.Add(AnswerMark(ctx_.answers, r.id), r.id);
  ctx_.written = &written;
  std::vector<std::pair<std::string, std::string>> set = {
      {std::string(kCapabilityXattr), "c"}, {"user.a", "1"}};
  auto record = [&] {
    return ctx_.db.Transaction([&] { return RecordXattrSet(ctx_, r.id, set); });
  };
  ASSERT_THAT(record(), IsOk());
  EXPECT_THAT(GetXattr(ctx_, r.id, kCapabilityXattr),
              IsOkAndHolds(std::nullopt));
  EXPECT_THAT(XattrsRecordedWhole(ctx_, r.id), IsOkAndHolds(true));
  for (std::string_view forgotten :
       {kCapabilityXattr, std::string_view("user.a")}) {
    SCOPED_TRACE(forgotten);
    ASSERT_THAT(record(), IsOk());
    ASSERT_THAT(ForgetXattr(ctx_, r.id, forgotten), IsOk());
    EXPECT_THAT(XattrsRecordedWhole(ctx_, r.id), IsOkAndHolds(false));
  }
  ctx_.written = nullptr;
}

// A name filled absent has a row only in an incomplete set: in a complete one
// no row says so.
TEST_F(MetadataCacheTest, ANameFilledAbsentInACompleteSetHasNoRow) {
  auto rows = [&](InodeId id) -> absl::StatusOr<size_t> {
    ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                     db_.Prepared("SELECT inode FROM xattrs WHERE inode = ?"));
    RETURN_IF_ERROR(stmt->Bind(1, id));
    std::vector<int64_t> found;
    RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
      found.push_back(row.Column<int64_t>(0));
      return absl::OkStatus();
    }));
    return found.size();
  };
  ASSERT_OK_AND_ASSIGN(UpsertResult r, Make(74));
  ASSERT_THAT(FillXattr(ctx_, BeginFill(ctx_), r.id, "user.a", std::nullopt),
              IsOkAndHolds(true));
  EXPECT_THAT(rows(r.id), IsOkAndHolds(1)) << "an incomplete set";
  ASSERT_THAT(ReplaceXattrs(ctx_, r.id, {}), IsOk());
  ASSERT_THAT(ForgetXattr(ctx_, r.id, "user.a"), IsOk());
  ASSERT_THAT(FillXattr(ctx_, BeginFill(ctx_), r.id, "user.a", std::nullopt),
              IsOkAndHolds(true));
  EXPECT_THAT(rows(r.id), IsOkAndHolds(0)) << "a complete one";
  EXPECT_THAT(GetXattr(ctx_, r.id, "user.a"),
              StatusIs(absl::StatusCode::kNotFound));
}

// A set that cannot be read is a failure, which the release says, and neither
// recorded whole nor not.
TEST_F(MetadataCacheTest, XattrsThatCannotBeReadAreAFailure) {
  ASSERT_THAT(db_.Exec("DROP TABLE xattrs"), IsOk());
  EXPECT_THAT(XattrsRecordedWhole(ctx_, 1), Not(IsOk()));
}

// Rows that cannot be read are a failure, not a number that no row has.
TEST_F(MetadataCacheTest, RowsOfANumberThatCannotBeReadAreAFailure) {
  ASSERT_THAT(db_.Exec("ALTER TABLE inodes RENAME TO hidden"), IsOk());
  EXPECT_THAT(RowsOfBackingNumber(ctx_, 1), Not(IsOk()));
  EXPECT_THAT(ForgetEverySide(ctx_), Not(IsOk()));
}

// A dirty table that cannot be read is no empty one: a sync point that took it
// for one would find nothing left to sync.
TEST_F(MetadataCacheTest, ADirtyTableThatCannotBeReadIsNotEmpty) {
  ASSERT_THAT(db_.Exec("DROP TABLE dirty"), IsOk());
  constexpr DirtyStretch kStretch = {.after = 0, .last = 10};
  EXPECT_THAT(SetDriving(ctx_, {}), Not(IsOk()));
  EXPECT_THAT(RecountCleared(ctx_), Not(IsOk()));
  EXPECT_THAT(StretchPast(ctx_, 0, 1), Not(IsOk()));
  EXPECT_THAT(NextDirty(ctx_, kStretch, DirtyKind::kAll), Not(IsOk()));
  EXPECT_THAT(ListCoveredNew(ctx_, kStretch, 1), Not(IsOk()));
  EXPECT_THAT(HoldersOf(ctx_, kRootInode), Not(IsOk()));
}

// A new object is covered if no directory that holds it has a row as old as
// the sync point's `before` (ListCoveredNew), or a failed one.
class CoveredNewTest : public MetadataCacheTest {
 protected:
  static constexpr uint64_t kBefore = 5;

  void SetUp() override {
    MetadataCacheTest::SetUp();
    ASSERT_OK_AND_ASSIGN(UpsertResult made, Make(80));
    file_ = made.id;
    ASSERT_OK_AND_ASSIGN(first_, MakeDir(kRootInode, "first", 81));
    ASSERT_OK_AND_ASSIGN(second_, MakeDir(kRootInode, "second", 82));
    ASSERT_THAT(db_.Exec("DELETE FROM dirty"), IsOk());
    ASSERT_THAT(LinkDentry(ctx_, first_, "x", file_), IsOk());
    ASSERT_THAT(db_.Exec("DELETE FROM dirty"), IsOk());
    stretch_ = {.after = 0, .last = file_ + first_ + second_};
  }

  absl::Status Row(InodeId id, uint64_t seq, int needs) {
    return db_.Exec(
        absl::StrCat("INSERT INTO dirty (inode, seq, needs) "
                     "VALUES (",
                     id, ", ", seq, ", ", needs, ")"));
  }

  absl::Status LinkSecondName() {
    return db_.Exec(absl::StrCat(
        "INSERT INTO dentries (parent, name, state, inode) VALUES (", second_,
        ", CAST('y' AS BLOB), 'present', ", file_, ")"));
  }

  InodeId file_ = 0;
  InodeId first_ = 0;
  InodeId second_ = 0;
  DirtyStretch stretch_;
};

TEST_F(CoveredNewTest, ANewObjectInADirectoryWithNoRowIsCovered) {
  ASSERT_THAT(Row(file_, 3, 0), IsOk());
  EXPECT_THAT(ListCoveredNew(ctx_, stretch_, kBefore),
              IsOkAndHolds(ElementsAre(file_)));
}

TEST_F(CoveredNewTest, ANewObjectOfADirectoryChangedAfterwardsIsCovered) {
  ASSERT_THAT(Row(file_, 3, 0), IsOk());
  ASSERT_THAT(Row(first_, kBefore + 1, 1), IsOk());
  EXPECT_THAT(ListCoveredNew(ctx_, stretch_, kBefore),
              IsOkAndHolds(ElementsAre(file_)));
}

TEST_F(CoveredNewTest, ANewObjectOfADirectoryWithAnOldRowIsNot) {
  ASSERT_THAT(Row(file_, 3, 0), IsOk());
  ASSERT_THAT(Row(first_, kBefore, 1), IsOk());
  EXPECT_THAT(ListCoveredNew(ctx_, stretch_, kBefore), IsOkAndHolds(IsEmpty()));
}

// Only a mutation row of the directory keeps its names from being durable: a
// directory's old access time (or an old unseen store) says nothing of them.
TEST_F(CoveredNewTest, ANewObjectOfADirectoryWithAnOldAccessTimeRowIsCovered) {
  ASSERT_THAT(Row(file_, 3, 0), IsOk());
  for (std::string_view reason : {"atime", "store"}) {
    ASSERT_THAT(db_.Exec(absl::StrCat(
                    "INSERT INTO dirty (inode, seq, needs, reason) VALUES (",
                    first_, ", ", kBefore, ", 1, '", reason, "')")),
                IsOk());
    EXPECT_THAT(ListCoveredNew(ctx_, stretch_, kBefore),
                IsOkAndHolds(ElementsAre(file_)))
        << reason;
    ASSERT_THAT(
        db_.Exec(absl::StrCat("DELETE FROM dirty WHERE inode = ", first_)),
        IsOk());
  }
}

TEST_F(CoveredNewTest, ANewObjectOfADirectoryThatFailedIsNot) {
  ASSERT_THAT(Row(file_, 3, 0), IsOk());
  ASSERT_THAT(Row(first_, kBefore + 1, 3), IsOk());
  EXPECT_THAT(ListCoveredNew(ctx_, stretch_, kBefore), IsOkAndHolds(IsEmpty()));
}

// One directory of two that hold it is enough (formal/writeback.tla,
// SweepsCreated: some directory that holds it, with no row or one that this
// point syncs): the file's row goes with the name in the directory with no
// row, and the other directory's old row stays, to be synced for itself.
TEST_F(CoveredNewTest, ANewObjectIsCoveredByOneCleanDirectoryOfTwo) {
  ASSERT_THAT(LinkSecondName(), IsOk());
  ASSERT_THAT(Row(file_, 3, 0), IsOk());
  ASSERT_THAT(Row(first_, 1, 1), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<InodeId> covered,
                       ListCoveredNew(ctx_, stretch_, kBefore));
  ASSERT_THAT(covered, ElementsAre(file_));
  ASSERT_THAT(ClearCoveredNew(ctx_, stretch_, kBefore, covered), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(first_)));
}

TEST_F(CoveredNewTest, ANewObjectWithAnOldRowAtEveryDirectoryIsNot) {
  ASSERT_THAT(LinkSecondName(), IsOk());
  ASSERT_THAT(Row(file_, 3, 0), IsOk());
  ASSERT_THAT(Row(first_, 1, 1), IsOk());
  ASSERT_THAT(Row(second_, kBefore, 3), IsOk());
  EXPECT_THAT(ListCoveredNew(ctx_, stretch_, kBefore), IsOkAndHolds(IsEmpty()));
}

TEST_F(CoveredNewTest, ANewObjectMadeAfterTheBeginningOrChangedSinceIsNot) {
  ASSERT_THAT(Row(file_, kBefore + 1, 0), IsOk());
  EXPECT_THAT(ListCoveredNew(ctx_, stretch_, kBefore), IsOkAndHolds(IsEmpty()));
  ASSERT_THAT(db_.Exec("UPDATE dirty SET seq = 3, needs = 1"), IsOk());
  EXPECT_THAT(ListCoveredNew(ctx_, stretch_, kBefore), IsOkAndHolds(IsEmpty()));
}

TEST_F(CoveredNewTest, ClearingKeepsTheRowOfAnObjectChangedMeanwhile) {
  ASSERT_THAT(Row(file_, 3, 0), IsOk());
  ASSERT_THAT(Row(second_, 3, 0), IsOk());
  ASSERT_THAT(db_.Exec(absl::StrCat("UPDATE dirty SET needs = 1 WHERE inode = ",
                                    second_)),
              IsOk());
  InodeId both[] = {file_, second_};
  ASSERT_THAT(ClearCoveredNew(ctx_, stretch_, kBefore, both), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(second_)));
}

// A cleared row is no longer known durable: its id leaves the durable set, or
// a later row of the id would be taken for one that is already synced. Only
// the ids that were cleared leave it.
TEST_F(CoveredNewTest, ClearingForgetsTheDurabilityOfTheClearedIdsOnly) {
  ASSERT_THAT(Row(file_, 3, 0), IsOk());
  for (InodeId id : {file_, first_, second_}) {
    ctx_.dirty.durable.insert({id, DirtyNeeds::kChanged});
  }
  InodeId cleared[] = {file_};
  ASSERT_THAT(ClearCoveredNew(ctx_, stretch_, kBefore, cleared), IsOk());
  EXPECT_FALSE(ctx_.dirty.durable.contains(file_));
  EXPECT_TRUE(ctx_.dirty.durable.contains(first_));
  EXPECT_TRUE(ctx_.dirty.durable.contains(second_));
}

TEST_F(MetadataCacheTest, XattrOpsOnMissingInode) {
  EXPECT_THAT(ListXattrs(ctx_, 999), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(GetXattr(ctx_, 999, "a"), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(CachedSetXattr(ctx_, 999, "a", "b"),
              StatusIs(absl::StatusCode::kNotFound));
}

// Each xattr name has its own present / absent / unknown state, and the
// set's completeness only means "a name with no row is absent": phase 1 of
// a Setxattr/Removexattr makes just that one name unknown, and phase 3
// makes it present or absent, without ever clearing completeness.
TEST_F(MetadataCacheTest, XattrStatesArePerName) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(UpsertResult r, Make(71));
  const std::vector<std::pair<std::string, std::string>> all = {
      {"user.a", "1"}, {"user.b", "2"}};
  ASSERT_THAT(ReplaceXattrs(ctx_, r.id, all), IsOk());

  // Phase 1 of setxattr(user.new), a name with no row in a complete set.
  // A reader that runs now (while phase 2 is under way) must see user.new
  // as unknown, not absent, and must not get a listing that omits it; but
  // every other name keeps its known state, absent ones included.
  ASSERT_THAT(BeginXattrChange(ctx_, r.id, "user.new"), IsOk());
  EXPECT_THAT(GetXattr(ctx_, r.id, "user.new"), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(ListXattrs(ctx_, r.id), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(GetXattr(ctx_, r.id, "user.a"),
              IsOkAndHolds(Optional(std::string("1"))));
  EXPECT_THAT(GetXattr(ctx_, r.id, "user.never"),
              StatusIs(absl::StatusCode::kNotFound));
  // Phase 3: present. The set is complete again with no refresh.
  ASSERT_THAT(CachedSetXattr(ctx_, r.id, "user.new", "3"), IsOk());
  EXPECT_THAT(
      ListXattrs(ctx_, r.id),
      IsOkAndHolds(Optional(ElementsAre("user.a", "user.b", "user.new"))));

  // Phase 1 of removexattr(user.a), a present name: unknown, then absent.
  ASSERT_THAT(BeginXattrChange(ctx_, r.id, "user.a"), IsOk());
  EXPECT_THAT(GetXattr(ctx_, r.id, "user.a"), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(ListXattrs(ctx_, r.id), IsOkAndHolds(std::nullopt));
  ASSERT_THAT(CachedRemoveXattr(ctx_, r.id, "user.a"), IsOk());
  EXPECT_THAT(GetXattr(ctx_, r.id, "user.a"),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(ListXattrs(ctx_, r.id),
              IsOkAndHolds(Optional(ElementsAre("user.b", "user.new"))));

  // ForgetXattr alone (no dirty-set bookkeeping) is the same phase-1 state.
  ASSERT_THAT(ForgetXattr(ctx_, r.id, "user.b"), IsOk());
  EXPECT_THAT(GetXattr(ctx_, r.id, "user.b"), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(GetXattr(ctx_, r.id, "user.never"),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(ListXattrs(ctx_, r.id), IsOkAndHolds(std::nullopt));
}

// With the set incomplete, an explicit absent row is still known absent (a
// removexattr's phase 3 needs no refresh to answer a later getxattr), and a
// name with no row is unknown.
TEST_F(MetadataCacheTest, XattrAbsentIsKnownWhileTheSetIsIncomplete) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(UpsertResult r, Make(72));
  ASSERT_THAT(BeginXattrChange(ctx_, r.id, "user.a"), IsOk());
  ASSERT_THAT(CachedRemoveXattr(ctx_, r.id, "user.a"), IsOk());
  EXPECT_THAT(GetXattr(ctx_, r.id, "user.a"),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(GetXattr(ctx_, r.id, "user.other"), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(ListXattrs(ctx_, r.id), IsOkAndHolds(std::nullopt));
  // A refresh replaces every row, absent ones included.
  const std::vector<std::pair<std::string, std::string>> all = {
      {"user.a", "back"}};
  ASSERT_THAT(ReplaceXattrs(ctx_, r.id, all), IsOk());
  EXPECT_THAT(GetXattr(ctx_, r.id, "user.a"),
              IsOkAndHolds(Optional(std::string("back"))));
  EXPECT_THAT(ListXattrs(ctx_, r.id),
              IsOkAndHolds(Optional(ElementsAre("user.a"))));
}

TEST_F(MetadataCacheTest, WriteRollsBackWithCallersTransaction) {
  absl::Status status = db_.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(Make(80).status());
    RETURN_IF_ERROR(SetNegative(ctx_, kRootInode, "n"));
    return absl::AbortedError("caller gives up");
  });
  EXPECT_THAT(status, StatusIs(absl::StatusCode::kAborted));
  EXPECT_FALSE(db_.InTransaction());
  EXPECT_THAT(CountRows(db_, "inodes"), IsOkAndHolds(1));
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "n"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));

  // And a failing nested write unwinds only itself.
  status = db_.Transaction([&]() -> absl::Status {
    RETURN_IF_ERROR(SetNegative(ctx_, kRootInode, "kept"));
    constexpr InodeId kNoSuchRow = 999;
    EXPECT_THAT(LinkDentry(ctx_, kRootInode, "linked", kNoSuchRow),
                StatusIs(absl::StatusCode::kNotFound));
    EXPECT_THAT(InvalidateInode(ctx_, kRootInode),
                StatusIs(absl::StatusCode::kInternal));
    return absl::OkStatus();
  });
  EXPECT_THAT(status, IsOk());
  EXPECT_FALSE(db_.InTransaction());
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "kept"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "linked"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
}

TEST_F(MetadataCacheTest, EnsureDirectoryKeepsExistingCompleteness) {
  ASSERT_OK_AND_ASSIGN(UpsertResult dir, Make(20, S_IFDIR | 0755));
  EXPECT_THAT(
      CountRows(db_, absl::StrCat("directories WHERE inode = ", dir.id)),
      IsOkAndHolds(0));
  ASSERT_THAT(EnsureDirectory(ctx_, dir.id), IsOk());
  EXPECT_THAT(IsDirComplete(ctx_, dir.id), IsOkAndHolds(false));
  EXPECT_THAT(
      CountRows(db_, absl::StrCat("directories WHERE inode = ", dir.id)),
      IsOkAndHolds(1));

  ASSERT_THAT(MarkDirComplete(ctx_, dir.id, true), IsOk());
  ASSERT_THAT(EnsureDirectory(ctx_, dir.id), IsOk());
  EXPECT_THAT(IsDirComplete(ctx_, dir.id), IsOkAndHolds(true));

  EXPECT_THAT(EnsureDirectory(ctx_, 999),
              StatusIs(absl::StatusCode::kNotFound));
}

// --- The durable dirty set
// ----------------------------------------------------

absl::StatusOr<int> Synchronous(sqlite3::Connection &db) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                   db.Prepared("PRAGMA synchronous"));
  ASSIGN_OR_RETURN(bool has_row, stmt->Step());
  RET_CHECK(has_row);
  int level = stmt->Column<int>(0);
  RETURN_IF_ERROR(stmt->Reset());
  return level;
}

constexpr int kSynchronousNormal = 1;
constexpr int kSynchronousFull = 2;

TEST_F(MetadataCacheTest, BeginMutationIsDurableUntilIdsAreKnownDirty) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  ASSERT_OK_AND_ASSIGN(UpsertResult g, Make(31));
  ctx_.dirty = {};
  ctx_.dirty.any = false;

  const InodeId both[] = {f.id, g.id};
  absl::StatusOr<int> level;
  ASSERT_THAT(BeginMutation(ctx_, both,
                            [&] {
                              level = Synchronous(db_);
                              return MarkAttrsUnknown(ctx_, f.id);
                            }),
              IsOk());
  // Committed with synchronous=FULL (a WAL fsync), in the same transaction
  // as the body.
  EXPECT_THAT(level, IsOkAndHolds(kSynchronousFull));
  EXPECT_THAT(Synchronous(db_), IsOkAndHolds(kSynchronousNormal));
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(f.id, g.id)));
  EXPECT_TRUE(ctx_.dirty.any);
  EXPECT_TRUE(ctx_.dirty.durable.contains(f.id));
  EXPECT_TRUE(ctx_.dirty.durable.contains(g.id));

  // Everything already durably dirty: no fsync needed.
  const InodeId just_g[] = {g.id};
  ASSERT_THAT(BeginMutation(ctx_, just_g,
                            [&] {
                              level = Synchronous(db_);
                              return absl::OkStatus();
                            }),
              IsOk());
  EXPECT_THAT(level, IsOkAndHolds(kSynchronousNormal));

  // One new id is enough to need it again.
  ASSERT_OK_AND_ASSIGN(UpsertResult h, Make(32));
  const InodeId g_and_h[] = {g.id, h.id};
  ASSERT_THAT(BeginMutation(ctx_, g_and_h,
                            [&] {
                              level = Synchronous(db_);
                              return absl::OkStatus();
                            }),
              IsOk());
  EXPECT_THAT(level, IsOkAndHolds(kSynchronousFull));
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(f.id, g.id, h.id)));

  // A failing body records nothing.
  ASSERT_OK_AND_ASSIGN(UpsertResult i, Make(33));
  const InodeId just_i[] = {i.id};
  EXPECT_THAT(
      BeginMutation(ctx_, just_i, [] { return absl::InternalError("no"); }),
      StatusIs(absl::StatusCode::kInternal));
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(f.id, g.id, h.id)));
  EXPECT_FALSE(ctx_.dirty.durable.contains(i.id));

  // A durable commit cannot nest inside a caller's transaction.
  EXPECT_THAT(db_.Transaction([&] {
    return BeginMutation(ctx_, just_i, [] { return absl::OkStatus(); })
        .status();
  }),
              StatusIs(absl::StatusCode::kFailedPrecondition));
}

// Phase 1 of every mutation kind names exactly the inodes it changes, and
// marks their state unknown, durably.
TEST_F(MetadataCacheTest, EveryMutationKindDirtiesWhatItChanges) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId a, MakeDir(kRootInode, "a", 20));
  ASSERT_OK_AND_ASSIGN(InodeId b, MakeDir(kRootInode, "b", 21));
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  ASSERT_OK_AND_ASSIGN(UpsertResult g, Make(31));
  ASSERT_THAT(LinkDentry(ctx_, a, "f", f.id), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, b, "g", g.id), IsOk());
  ASSERT_THAT(CachedSetXattr(ctx_, f.id, "user.k", "v"), IsOk());
  ASSERT_THAT(CachedSetXattr(ctx_, f.id, "user.other", "w"), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, a, true), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, b, true), IsOk());

  auto reset = [&]() -> absl::Status {
    RETURN_IF_ERROR(SyncClear());
    using Row = std::pair<InodeId, uint64_t>;
    for (auto [id, ino] :
         {Row{a, 20}, Row{b, 21}, Row{f.id, 30}, Row{g.id, 31}}) {
      RETURN_IF_ERROR(UpdateAttr(ctx_, id, Stx(ino, S_IFREG)));
    }
    RETURN_IF_ERROR(MarkDirComplete(ctx_, a, true));
    return MarkDirComplete(ctx_, b, true);
  };
  auto valid = [&](InodeId id) {
    absl::StatusOr<CachedAttr> attr = GetAttr(ctx_, id);
    return attr.ok() && attr->valid;
  };

  // Create of "new" in a.
  ASSERT_THAT(reset(), IsOk());
  ASSERT_THAT(SetNegative(ctx_, a, "new"), IsOk());
  ASSERT_THAT(BeginCreate(ctx_, a, "new"), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(a)));
  EXPECT_TRUE(ctx_.dirty.durable.contains(a));
  EXPECT_THAT(CachedLookup(ctx_, a, "new"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
  EXPECT_THAT(IsDirComplete(ctx_, a), IsOkAndHolds(false));

  // Unlink of a/f.
  ASSERT_THAT(reset(), IsOk());
  ASSERT_THAT(BeginRemove(ctx_, a, "f", f.id), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(a, f.id)));
  EXPECT_THAT(CachedLookup(ctx_, a, "f"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
  EXPECT_FALSE(valid(a));
  EXPECT_FALSE(valid(f.id));
  EXPECT_TRUE(valid(b));
  ASSERT_THAT(LinkDentry(ctx_, a, "f", f.id), IsOk());

  // Rename of a/f over b/g.
  ASSERT_THAT(reset(), IsOk());
  ASSERT_THAT(BeginRename(ctx_, a, "f", b, "g", PlanOf(a, b, f.id, g.id)),
              IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(a, b, f.id, g.id)));
  EXPECT_THAT(CachedLookup(ctx_, a, "f"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
  EXPECT_THAT(CachedLookup(ctx_, b, "g"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
  for (InodeId id : {a, b, f.id, g.id}) EXPECT_FALSE(valid(id)) << id;
  // And without a destination.
  ASSERT_THAT(reset(), IsOk());
  ASSERT_THAT(
      BeginRename(ctx_, a, "x", a, "y", PlanOf(a, a, f.id, std::nullopt)),
      IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(a, f.id)));
  ASSERT_THAT(LinkDentry(ctx_, a, "f", f.id), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, b, "g", g.id), IsOk());

  // Link of f as b/h.
  ASSERT_THAT(reset(), IsOk());
  ASSERT_THAT(BeginLink(ctx_, f.id, b, "h"), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(b, f.id)));
  EXPECT_FALSE(valid(b));
  EXPECT_FALSE(valid(f.id));
  EXPECT_TRUE(valid(a));
  EXPECT_THAT(IsDirComplete(ctx_, b), IsOkAndHolds(false));
  ASSERT_THAT(SetNegative(ctx_, b, "h"), IsOk());

  // Setattr / writable open / write / fallocate of g.
  ASSERT_THAT(reset(), IsOk());
  ASSERT_THAT(BeginAttrChange(ctx_, g.id), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(g.id)));
  EXPECT_FALSE(valid(g.id));
  EXPECT_THAT(IsDirComplete(ctx_, b), IsOkAndHolds(true));
  // With side-effect xattrs: each becomes unknown, even one with no row in
  // a complete set; the others keep their state.
  ASSERT_THAT(reset(), IsOk());
  const std::vector<std::pair<std::string, std::string>> g_xattrs = {
      {"user.keep", "1"}, {"security.capability", "cap"}};
  ASSERT_THAT(ReplaceXattrs(ctx_, g.id, g_xattrs), IsOk());
  const std::string_view side_effects[] = {"security.capability",
                                           "system.posix_acl_access"};
  ASSERT_THAT(
      BeginAttrChange(ctx_, g.id,
                      SideEffectXattrs{.changed = side_effects, .removed = {}}),
      IsOk());
  EXPECT_FALSE(valid(g.id));
  EXPECT_THAT(GetXattr(ctx_, g.id, "security.capability"),
              IsOkAndHolds(std::nullopt));
  EXPECT_THAT(GetXattr(ctx_, g.id, "system.posix_acl_access"),
              IsOkAndHolds(std::nullopt));
  EXPECT_THAT(GetXattr(ctx_, g.id, "user.keep"),
              IsOkAndHolds(Optional(std::string("1"))));
  EXPECT_THAT(GetXattr(ctx_, g.id, "user.never"),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(ListXattrs(ctx_, g.id), IsOkAndHolds(std::nullopt));
  // Xattrs the change can only remove: one held absent stays absent and is
  // not read back; one present, or unknown, is forgotten and read back, as
  // a changed one is.
  for (std::string_view held : {"absent", "present", "unknown"}) {
    ASSERT_THAT(reset(), IsOk());
    std::vector<std::pair<std::string, std::string>> xattrs = {
        {"user.keep", "1"}};
    if (held == "present") xattrs.emplace_back("security.capability", "cap");
    ASSERT_THAT(ReplaceXattrs(ctx_, g.id, xattrs), IsOk());
    if (held == "unknown") {
      ASSERT_THAT(ForgetXattr(ctx_, g.id, "security.capability"), IsOk());
    }
    std::string_view changed[] = {"system.posix_acl_access"};
    std::string_view removed[] = {"security.capability"};
    std::vector<std::string_view> forgotten;
    ASSERT_THAT(BeginAttrChange(ctx_, g.id,
                                SideEffectXattrs{.changed = changed,
                                                 .removed = removed,
                                                 .forgotten = &forgotten}),
                IsOk())
        << held;
    EXPECT_FALSE(valid(g.id)) << held;
    EXPECT_THAT(GetXattr(ctx_, g.id, "system.posix_acl_access"),
                IsOkAndHolds(std::nullopt))
        << held;
    if (held == "absent") {
      EXPECT_THAT(GetXattr(ctx_, g.id, "security.capability"),
                  StatusIs(absl::StatusCode::kNotFound));
      EXPECT_THAT(forgotten, ElementsAre("system.posix_acl_access"));
    } else {
      EXPECT_THAT(GetXattr(ctx_, g.id, "security.capability"),
                  IsOkAndHolds(std::nullopt))
          << held;
      EXPECT_THAT(forgotten,
                  ElementsAre("system.posix_acl_access", "security.capability"))
          << held;
    }
  }

  // One that the filesystem shows under two names is forgotten under both.
  {
    ASSERT_THAT(reset(), IsOk());
    static constexpr XattrNames kNames[] = {
        {.name = "user.a", .other = "user.b"}};
    ctx_.filesystem.two_named_xattrs = kNames;
    std::string_view changed[] = {"user.b"};
    std::vector<std::string_view> forgotten;
    ASSERT_THAT(BeginAttrChange(ctx_, g.id,
                                SideEffectXattrs{.changed = changed,
                                                 .removed = {},
                                                 .forgotten = &forgotten}),
                IsOk());
    EXPECT_THAT(forgotten, ElementsAre("user.b", "user.a"));
    EXPECT_THAT(GetXattr(ctx_, g.id, "user.a"), IsOkAndHolds(std::nullopt));
    ctx_.filesystem.two_named_xattrs = {};
  }

  // Setxattr / removexattr of user.k on f.
  ASSERT_THAT(reset(), IsOk());
  ASSERT_THAT(BeginXattrChange(ctx_, f.id, "user.k"), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(f.id)));
  EXPECT_FALSE(valid(f.id));
  EXPECT_THAT(GetXattr(ctx_, f.id, "user.k"), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(GetXattr(ctx_, f.id, "user.other"),
              IsOkAndHolds(Optional(std::string("w"))));
}

// A rename's and an unlink's phase 1 verify nothing (the kernel's lock on
// their parents keeps what the caller resolved what the names hold) and so
// refuse nothing: not for a mutation of an inode they name that ended since
// the caller resolved, nor for one still in flight, which only takes away
// their phase 3's ownership.
TEST_F(MetadataCacheTest, BeginRenameAndBeginRemoveRefuseNothing) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 20));
  ASSERT_OK_AND_ASSIGN(UpsertResult x, Make(30));
  ASSERT_OK_AND_ASSIGN(UpsertResult y, Make(31));
  ASSERT_THAT(LinkDentry(ctx_, d, "x", x.id), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, d, "y", y.id), IsOk());

  for (InodeId changed : {d, x.id, y.id}) {
    SCOPED_TRACE(changed);
    ASSERT_THAT(BeginAttrChange(ctx_, changed), IsOk());  // Ends at once.
    ASSERT_OK_AND_ASSIGN(
        Mutation rename,
        BeginRename(ctx_, d, "x", d, "y", PlanOf(d, d, x.id, y.id)));
    EXPECT_TRUE(rename.Owns(d));
    rename.End();
    ASSERT_THAT(BeginAttrChange(ctx_, changed), IsOk());
    ASSERT_OK_AND_ASSIGN(Mutation unlink, BeginRemove(ctx_, d, "x", x.id));
    EXPECT_TRUE(unlink.Owns(d));
    unlink.End();
  }
  ASSERT_OK_AND_ASSIGN(Mutation other, BeginAttrChange(ctx_, x.id));
  ASSERT_OK_AND_ASSIGN(Mutation rename, BeginRename(ctx_, d, "x", d, "y",
                                                    PlanOf(d, d, x.id, y.id)));
  EXPECT_FALSE(rename.Owns(x.id));
  ASSERT_OK_AND_ASSIGN(Mutation unlink, BeginRemove(ctx_, d, "x", x.id));
  EXPECT_FALSE(unlink.Owns(x.id));
}

// A LINK's phase 1 counts its link before it happens, so that the row's count
// is never below the object's (row F3078; schema.sql, inodes.nlink).
TEST_F(MetadataCacheTest, ALinkIsCountedBeforeItHappens) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(70));
  ASSERT_OK_AND_ASSIGN(CachedAttr before, GetAttr(ctx_, f.id));
  ASSERT_THAT(BeginLink(ctx_, f.id, kRootInode, "m"), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr linked, GetAttr(ctx_, f.id));
  EXPECT_EQ(linked.st.st_nlink, before.st.st_nlink + 1);
  EXPECT_FALSE(linked.valid);
}

// A phase 1 fails, whole, if the object has no row or the row cannot be
// written: no syscall follows one that did not say so.
TEST_F(MetadataCacheTest, APhaseOneThatCannotSayWhatItKnowsFails) {
  AssertMayWaitForDisk();
  constexpr InodeId kNoSuchRow = 999;
  EXPECT_THAT(BeginRemove(ctx_, kRootInode, "n", kNoSuchRow),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(BeginLink(ctx_, kNoSuchRow, kRootInode, "n"),
              StatusIs(absl::StatusCode::kNotFound));
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(77));
  ASSERT_THAT(
      db_.Exec(absl::StrCat("CREATE TEMP TRIGGER refuse BEFORE UPDATE ON "
                            "inodes WHEN OLD.id = ",
                            f.id,
                            " BEGIN SELECT RAISE(ABORT, 'refused'); "
                            "END")),
      IsOk());
  EXPECT_THAT(BeginRemove(ctx_, kRootInode, "n", f.id), Not(IsOk()));
  EXPECT_THAT(BeginLink(ctx_, f.id, kRootInode, "n"), Not(IsOk()));
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse"), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(::testing::IsEmpty()));
}

// A probe whose times are no times still says how many links there are: the
// recorded count must not stay below them.
TEST_F(MetadataCacheTest, AProbeWithNoTimesRecordsTheLinkCount) {
  constexpr uint32_t kNoNanoseconds = 2'000'000'000;
  constexpr uint64_t kIno = 73;
  constexpr mode_t kMode = S_IFREG | 0644;
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(kIno, kMode));
  ASSERT_OK_AND_ASSIGN(CachedAttr before, GetAttr(ctx_, f.id));
  struct statx stx = Stx(kIno, kMode);
  stx.stx_nlink = static_cast<uint32_t>(before.st.st_nlink) + 1;
  stx.stx_mtime.tv_nsec = kNoNanoseconds;
  ASSERT_THAT(UpsertInode(ctx_, BeginFill(ctx_), Handle("h73"), stx, 0,
                          StatOnDisk::kNotKnownToDiffer),
              IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr after, GetAttr(ctx_, f.id));
  EXPECT_EQ(after.st.st_nlink, stx.stx_nlink);
  EXPECT_FALSE(after.valid);
}

TEST_F(MetadataCacheTest, MarkDirtyIsNotDurableAndClearDirtyKeeps) {
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  ASSERT_OK_AND_ASSIGN(UpsertResult g, Make(31));
  ASSERT_THAT(SyncClear(), IsOk());
  EXPECT_FALSE(ctx_.dirty.any);

  const InodeId ids[] = {f.id, g.id};
  ASSERT_THAT(MarkDirty(ctx_, ids), IsOk());
  EXPECT_TRUE(ctx_.dirty.any);
  EXPECT_FALSE(ctx_.dirty.durable.contains(f.id));
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(f.id, g.id)));

  const InodeId keep[] = {g.id};
  ASSERT_THAT(SyncClear(keep), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(g.id)));
  EXPECT_TRUE(ctx_.dirty.any);
  EXPECT_TRUE(ctx_.dirty.durable.empty());
  ASSERT_THAT(SyncClear(), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(::testing::IsEmpty()));
  EXPECT_FALSE(ctx_.dirty.any);
}

// The kept rows a sync point puts back are written in inode order, not in
// the order of a hash set (which an absl hash seeds with an address, so a
// change of the binary's layout would reorder the cache database's writes).
// Thirty inodes, kept as a list from the highest down: a hash order equal to
// the inode order by chance is one in 30!.
TEST_F(MetadataCacheTest, ClearDirtyPutsBackTheKeptRowsInInodeOrder) {
  // chosen: thirty inodes, so that a hash order equal to the inode order by
  // chance is one in 30!.
  constexpr uint64_t kFirstIno = 100;
  constexpr uint64_t kInodes = 30;
  std::vector<InodeId> ids;
  for (uint64_t ino = kFirstIno; ino < kFirstIno + kInodes; ++ino) {
    ASSERT_OK_AND_ASSIGN(UpsertResult made, Make(ino));
    ids.push_back(made.id);
  }
  ASSERT_THAT(SyncClear(), IsOk());
  ASSERT_THAT(MarkDirty(ctx_, ids), IsOk());
  ASSERT_THAT(StartPhase1OrderLog(db_), IsOk());
  std::vector<InodeId> keep(ids.rbegin(), ids.rend());
  ASSERT_THAT(SyncClear(keep), IsOk());
  EXPECT_THAT(Phase1Order(db_), IsOkAndHolds(ElementsAreArray(ids)));
}

// formal/ finding sync_during_mutation: a sync point clears only the rows
// its syncfs covers. A row stays if a mutation of its inode was in flight
// at any moment between BeginSync (just before the syncfs) and ClearDirty,
// or if it was added after BeginSync.
TEST_F(MetadataCacheTest, ClearDirtyKeepsWhatChangedDuringTheSync) {
  AssertMayWaitForDisk();
  constexpr uint64_t kFirst = 30;
  constexpr uint64_t kInodes = 7;  // The names below.
  std::vector<InodeId> ids;
  for (uint64_t ino = kFirst; ino < kFirst + kInodes; ++ino) {
    ASSERT_OK_AND_ASSIGN(UpsertResult r, Make(ino));
    ids.push_back(r.id);
  }
  const InodeId done = ids[0], across = ids[1], ended = ids[2], again = ids[3],
                late = ids[4], added = ids[5], kept = ids[6];
  ASSERT_THAT(SyncClear(), IsOk());

  // Before the sync point: `done` was mutated (and finished); `across` and
  // `ended` have a mutation in flight; `again` was mutated and finished;
  // `kept` has a writable open.
  ASSERT_THAT(BeginAttrChange(ctx_, done), IsOk());  // Ends at once.
  ASSERT_OK_AND_ASSIGN(Mutation m_across, BeginAttrChange(ctx_, across));
  ASSERT_OK_AND_ASSIGN(Mutation m_ended, BeginAttrChange(ctx_, ended));
  ASSERT_THAT(BeginAttrChange(ctx_, again), IsOk());
  ASSERT_THAT(BeginAttrChange(ctx_, kept), IsOk());

  SyncSnapshot synced = BeginSync(ctx_);
  // While the syncfs runs: `ended`'s mutation ends (its syscall may have
  // come after the syncfs started), `again` is mutated again, `late` gets
  // a mutation that is still in flight, and `added` is made dirty by a
  // phase 3 (MarkDirty).
  m_ended.End();
  ASSERT_THAT(BeginAttrChange(ctx_, again), IsOk());
  ASSERT_OK_AND_ASSIGN(Mutation m_late, BeginAttrChange(ctx_, late));
  const InodeId added_ids[] = {added};
  ASSERT_THAT(MarkDirty(ctx_, added_ids), IsOk());

  const InodeId keep[] = {kept};
  int64_t cleared = -1;
  ASSERT_THAT(ClearDirty(ctx_, synced, keep, &cleared), IsOk());
  EXPECT_EQ(cleared, 1) << "the rows it deleted";
  // Only `done` was covered by the syncfs.
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(across, ended, again,
                                                        late, added, kept)));
  EXPECT_TRUE(ctx_.dirty.any);
  EXPECT_TRUE(ctx_.dirty.durable.empty());

  // The next sync point, with the mutations still in flight then over.
  ASSERT_THAT(SyncClear(keep), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(across, late, kept)));
  m_across.End();
  m_late.End();
  ASSERT_THAT(SyncClear(keep), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(kept)));
  EXPECT_TRUE(ctx_.dirty.any);
  ASSERT_THAT(SyncClear(), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(::testing::IsEmpty()));
  EXPECT_FALSE(ctx_.dirty.any);
}

// A writable open's writes lie between its phase 1 and the last release
// (EndWrites), which dcfs never sees one by one. Each half of the sync
// point's protection, alone:
//  - an inode open for writing when BeginSync ran keeps its row even if the
//    open is gone by ClearDirty and nothing told the guards (the backstop);
//  - EndWrites is a guard event: a release after BeginSync keeps the row
//    even if the snapshot did not list the open, and a fill snapshot from
//    before the release cannot record anything.
TEST_F(MetadataCacheTest, ClearDirtyKeepsWhatWasOpenForWritingDuringTheSync) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  ASSERT_OK_AND_ASSIGN(UpsertResult g, Make(31));
  ASSERT_THAT(SyncClear(), IsOk());
  absl::flat_hash_set<int64_t> open_for_write;
  ctx_.open_for_write = &open_for_write;

  // The backstop: f is open for writing at BeginSync, and released (with
  // no EndWrites) before ClearDirty.
  open_for_write.insert(f.id);
  ASSERT_THAT(BeginAttrChange(ctx_, f.id), IsOk());  // BeginWriting.
  SyncSnapshot synced = BeginSync(ctx_);
  EXPECT_THAT(synced.open_for_write, ElementsAre(f.id));
  open_for_write.erase(f.id);
  ASSERT_THAT(ClearDirty(ctx_, synced, {}), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(f.id)));
  // A written file's row, which its own fsync alone clears.
  ASSERT_THAT(ClearSynced(ctx_, BeginObjectSync(ctx_), f.id), IsOkAndHolds(1));
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(::testing::IsEmpty()));

  // The guard event: g's release (EndWrites) comes after a BeginSync that
  // did not see g open.
  ASSERT_THAT(BeginAttrChange(ctx_, g.id), IsOk());
  const CacheFill fill = BeginFill(ctx_);
  synced = BeginSync(ctx_);
  EXPECT_THAT(synced.open_for_write, ::testing::IsEmpty());
  EndWrites(ctx_, g.id);
  EXPECT_FALSE(CanFill(ctx_, fill, g.id));
  EXPECT_TRUE(CanFill(ctx_, fill, f.id));
  EXPECT_TRUE(CanFill(ctx_, BeginFill(ctx_), g.id));
  ASSERT_THAT(ClearDirty(ctx_, synced, {}), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(g.id)));
  ASSERT_THAT(SyncClear(), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(::testing::IsEmpty()));
  ctx_.open_for_write = nullptr;
}

// A sync point during which nothing moved (no mutation began or ended, no
// writable open ended, nothing in flight) clears exactly the rows not
// kept. Kept: `keep`, and what was open for writing at BeginSync; not
// added: a `keep` inode that was not dirty.
TEST_F(MetadataCacheTest, ClearDirtyWhenNothingMovedIsExact) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  ASSERT_OK_AND_ASSIGN(UpsertResult g, Make(31));
  ASSERT_OK_AND_ASSIGN(UpsertResult h, Make(32));
  ASSERT_OK_AND_ASSIGN(UpsertResult k, Make(33));
  ASSERT_THAT(SyncClear(), IsOk());
  for (InodeId id : {f.id, g.id, h.id}) {
    ASSERT_THAT(BeginAttrChange(ctx_, id), IsOk());  // Ends at once.
  }
  absl::flat_hash_set<int64_t> open_for_write = {h.id};
  ctx_.open_for_write = &open_for_write;
  SyncSnapshot synced = BeginSync(ctx_);
  open_for_write.clear();
  ctx_.open_for_write = nullptr;
  ASSERT_EQ(ctx_.fills.seq, synced.fills.seq);
  ASSERT_TRUE(ctx_.fills.inflight.empty());

  const InodeId keep[] = {g.id, k.id};
  ASSERT_THAT(ClearDirty(ctx_, synced, keep), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(g.id, h.id)));
  EXPECT_TRUE(ctx_.dirty.any);
  ASSERT_THAT(SyncClear(), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(::testing::IsEmpty()));
  EXPECT_FALSE(ctx_.dirty.any);
}

// The clock alone does not tell: a mutation in flight since before
// BeginSync moves nothing during the syncfs, but its syscall may come
// after it, so its row stays.
TEST_F(MetadataCacheTest, ClearDirtyKeepsAMutationInFlightWhenNothingMoved) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  ASSERT_OK_AND_ASSIGN(UpsertResult m, Make(31));
  ASSERT_THAT(SyncClear(), IsOk());
  ASSERT_THAT(BeginAttrChange(ctx_, f.id), IsOk());
  ASSERT_OK_AND_ASSIGN(Mutation in_flight, BeginAttrChange(ctx_, m.id));
  SyncSnapshot synced = BeginSync(ctx_);
  ASSERT_EQ(ctx_.fills.seq, synced.fills.seq);
  int64_t cleared = -1;
  ASSERT_THAT(ClearDirty(ctx_, synced, {}, &cleared), IsOk());
  EXPECT_EQ(cleared, 1) << "the rows it deleted";
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(m.id)));
  in_flight.End();
  ASSERT_THAT(SyncClear(), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(::testing::IsEmpty()));
}

// Step 23.11 (the 12.12 audit's G15): a row MarkDirty inserts during a
// sync point with no mutation and no clock movement (RecordTmpfile's mark,
// a fill's born-dirty row) was not in BeginSync's snapshot, so the per-row
// rule keeps it: every insert stamps its row past the snapshot
// (Context::dirty.seq).
TEST_F(MetadataCacheTest, ClearDirtyKeepsARowMarkedAfterTheSnapshot) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  ASSERT_OK_AND_ASSIGN(UpsertResult n, Make(31));
  ASSERT_THAT(SyncClear(), IsOk());
  ASSERT_THAT(BeginAttrChange(ctx_, f.id), IsOk());  // Ends at once.
  SyncSnapshot synced = BeginSync(ctx_);
  const InodeId marked[] = {n.id};
  ASSERT_THAT(MarkDirty(ctx_, marked), IsOk());
  ASSERT_EQ(ctx_.fills.seq, synced.fills.seq);
  ASSERT_THAT(ClearDirty(ctx_, synced, {}), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(n.id)));
}

// If the fill guards forgot which inodes were mutated since BeginSync
// (FillGuards::touched was pruned, raising the floor past the snapshot),
// a sync point cannot tell which rows its syncfs covers, and keeps them
// all. A small prune bound (FillGuards::max_touched) gets there with three
// mutations instead of 65536.
TEST_F(MetadataCacheTest, ClearDirtyKeepsEverythingPastTheFloor) {
  AssertMayWaitForDisk();
  ctx_.fills.max_touched = 2;
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  ASSERT_OK_AND_ASSIGN(UpsertResult g, Make(31));
  ASSERT_OK_AND_ASSIGN(UpsertResult h, Make(32));
  ASSERT_THAT(SyncClear(), IsOk());
  ASSERT_THAT(BeginAttrChange(ctx_, f.id), IsOk());
  SyncSnapshot synced = BeginSync(ctx_);
  const CacheFill before = BeginFill(ctx_);

  // During the syncfs: g's mutation fills `touched` to its bound, and h's
  // (a new inode) prunes it.
  ASSERT_THAT(BeginAttrChange(ctx_, g.id), IsOk());
  ASSERT_LE(ctx_.fills.floor, synced.fills.seq);
  ASSERT_THAT(BeginAttrChange(ctx_, h.id), IsOk());
  EXPECT_GT(ctx_.fills.floor, synced.fills.seq);
  EXPECT_LE(ctx_.fills.touched.size(), 2u);
  EXPECT_FALSE(CanFill(ctx_, before, f.id));
  EXPECT_TRUE(CanFill(ctx_, BeginFill(ctx_), f.id));

  // f was not mutated since the snapshot, but the guards no longer know.
  ASSERT_THAT(ClearDirty(ctx_, synced, {}), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(f.id, g.id, h.id)));
}

TEST_F(MetadataCacheTest, RecoverDirtyForgetsExactlyTheDirtyEntries) {
  // Dirty: directory d (with a child and a negative entry), file f (with
  // xattrs, linked from the root and from d), symlink s. Clean: directory
  // c (with a child), file k.
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 20));
  ASSERT_OK_AND_ASSIGN(InodeId c, MakeDir(kRootInode, "c", 21));
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  ASSERT_OK_AND_ASSIGN(UpsertResult s, Make(31, S_IFLNK | 0777));
  ASSERT_OK_AND_ASSIGN(UpsertResult k, Make(32));
  ASSERT_OK_AND_ASSIGN(UpsertResult dchild, Make(33));
  ASSERT_OK_AND_ASSIGN(UpsertResult cchild, Make(34));
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "f", f.id), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, d, "f2", f.id), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "s", s.id), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "k", k.id), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, d, "x", dchild.id), IsOk());
  ASSERT_THAT(SetNegative(ctx_, d, "neg"), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, c, "y", cchild.id), IsOk());
  ASSERT_THAT(SetNegative(ctx_, c, "neg"), IsOk());
  const std::vector<std::pair<std::string, std::string>> f_xattrs = {
      {"user.a", "1"}};
  const std::vector<std::pair<std::string, std::string>> k_xattrs = {
      {"user.b", "2"}};
  ASSERT_THAT(ReplaceXattrs(ctx_, f.id, f_xattrs), IsOk());
  ASSERT_THAT(ReplaceXattrs(ctx_, k.id, k_xattrs), IsOk());
  ASSERT_THAT(SetSymlink(ctx_, s.id, "target"), IsOk());
  for (InodeId dir : {kRootInode, d, c}) {
    ASSERT_THAT(MarkDirComplete(ctx_, dir, true), IsOk());
  }
  ASSERT_THAT(SyncClear(), IsOk());
  const InodeId dirty[] = {d, f.id, s.id, 999 /* no row any more */};
  ASSERT_THAT(MarkDirty(ctx_, dirty), IsOk());

  EXPECT_THAT(RecoverDirty(ctx_), IsOkAndHolds(4));
  // The dirty set stays until a sync point (step 12.6b): the crashed run's
  // backing changes may not be durable yet.
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(::testing::UnorderedElementsAre(
                                   d, f.id, s.id, 999)));
  EXPECT_TRUE(ctx_.dirty.any);

  // d: attributes unknown, listing forgotten (positive and negative) and
  // incomplete, and its own dentry forgotten, so the root is incomplete.
  ASSERT_OK_AND_ASSIGN(CachedAttr d_attr, GetAttr(ctx_, d));
  EXPECT_FALSE(d_attr.valid);
  EXPECT_THAT(CountRows(db_, absl::StrCat("dentries WHERE state != 'unknown' "
                                          "AND parent = ",
                                          d)),
              IsOkAndHolds(0));
  EXPECT_THAT(IsDirComplete(ctx_, d), IsOkAndHolds(false));
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "d"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(false));
  // f: attributes and xattrs unknown (rows gone), every dentry to it gone.
  ASSERT_OK_AND_ASSIGN(CachedAttr f_attr, GetAttr(ctx_, f.id));
  EXPECT_FALSE(f_attr.valid);
  EXPECT_THAT(ListXattrs(ctx_, f.id), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(GetXattr(ctx_, f.id, "user.a"), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(CountRows(db_, absl::StrCat("dentries WHERE inode = ", f.id)),
              IsOkAndHolds(0));
  // s: target forgotten.
  EXPECT_THAT(CachedReadlink(ctx_, s.id),
              StatusIs(absl::StatusCode::kNotFound));
  // The rows themselves (and their generations) are kept.
  EXPECT_THAT(GetGeneration(ctx_, f.id), IsOkAndHolds(f.fuse_gen));
  EXPECT_THAT(GetAttr(ctx_, dchild.id), IsOk());

  // Everything clean is untouched.
  for (InodeId id : {c, k.id, cchild.id, dchild.id}) {
    ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, id));
    EXPECT_TRUE(attr.valid) << id;
  }
  EXPECT_THAT(IsDirComplete(ctx_, c), IsOkAndHolds(true));
  EXPECT_THAT(CachedLookup(ctx_, c, "y"), IsOkAndHolds(IsFoundAs(cchild.id)));
  EXPECT_THAT(CachedLookup(ctx_, c, "neg"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "c"), IsOkAndHolds(IsFoundAs(c)));
  EXPECT_THAT(CachedLookup(ctx_, kRootInode, "k"),
              IsOkAndHolds(IsFoundAs(k.id)));
  EXPECT_THAT(ListXattrs(ctx_, k.id),
              IsOkAndHolds(Optional(ElementsAre("user.b"))));

  // Recovering again (a crash during recovery) finds the same rows and
  // changes nothing more; after a sync point nothing is dirty and there is
  // nothing to do.
  EXPECT_THAT(RecoverDirty(ctx_), IsOkAndHolds(4));
  EXPECT_THAT(IsDirComplete(ctx_, c), IsOkAndHolds(true));
  ASSERT_THAT(SyncClear(), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(::testing::IsEmpty()));
  EXPECT_THAT(RecoverDirty(ctx_), IsOkAndHolds(0));
}

// A recovery that cannot forget an unseen store's security.capability (row
// F3014; here the write refused) is undone whole: the attributes it had
// made unknown in the same transaction are current again, the capability is
// still the recorded one, and the row stays for the next start's recovery.
TEST_F(MetadataCacheTest, ARecoveryThatCannotForgetTheCapabilityIsUndone) {
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  std::vector<std::pair<std::string, std::string>> xattrs = {
      {std::string(kCapabilityXattr), "c"}};
  ASSERT_THAT(ReplaceXattrs(ctx_, f.id, xattrs), IsOk());
  ASSERT_THAT(SyncClear(), IsOk());
  ASSERT_THAT(ctx_.db.Transaction([&] { return MarkUnseenStore(ctx_, f.id); }),
              IsOk());
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_forget BEFORE INSERT ON "
                       "xattrs BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  EXPECT_THAT(RecoverDirty(ctx_), Not(IsOk()));
  ASSERT_THAT(db_.Exec("DROP TRIGGER refuse_forget"), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f.id));
  EXPECT_TRUE(attr.valid);
  EXPECT_THAT(GetXattr(ctx_, f.id, kCapabilityXattr),
              IsOkAndHolds(Optional(std::string("c"))));
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(f.id)));
}

// Audit F5: a create-family op changes the parent's mtime/ctime (and nlink,
// for mkdir), so its phase 1 must mark the parent's attributes unknown,
// like BeginRemove/BeginRename/BeginLink do. Simulates a crash (or any
// reader) between phase 1 and phase 3 of a mkdir: the parent's pre-create
// attributes must not be served as current.
TEST_F(MetadataCacheTest, BeginCreateMarksTheParentsAttributesUnknown) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 20));
  ASSERT_OK_AND_ASSIGN(CachedAttr before, GetAttr(ctx_, d));
  ASSERT_TRUE(before.valid);
  ASSERT_THAT(BeginCreate(ctx_, d, "new"), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr after, GetAttr(ctx_, d));
  EXPECT_FALSE(after.valid);
}

// Audit F4: a mutation's phase 3 must not undo something another request
// made unknown in between. With per-name dentry states there is no
// completeness to restore any more; this simulates the same interleaving:
// phase 1 of a create in d, then a concurrent request that invalidates
// sibling s, then phase 3. "s" -- which exists -- must stay unknown, not
// become absent.
TEST_F(MetadataCacheTest, PhaseThreeDoesNotUndoAnotherInvalidation) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 20));
  ASSERT_OK_AND_ASSIGN(UpsertResult s, Make(21));
  ASSERT_THAT(LinkDentry(ctx_, d, "s", s.id), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, d, true), IsOk());

  ASSERT_THAT(BeginCreate(ctx_, d, "new"), IsOk());
  ASSERT_THAT(InvalidateInode(ctx_, s.id), IsOk());
  ASSERT_THAT(SetNegative(ctx_, d, "new"), IsOk());  // phase 3
  EXPECT_THAT(CachedLookup(ctx_, d, "s"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
  EXPECT_THAT(IsDirComplete(ctx_, d), IsOkAndHolds(false));

  // The same with an out-of-band change detected meanwhile: new names may
  // have appeared, so the listing is incomplete.
  ASSERT_THAT(BeginCreate(ctx_, d, "new2"), IsOk());
  ASSERT_THAT(ForgetNegativeDentries(ctx_, d), IsOk());
  ASSERT_THAT(SetNegative(ctx_, d, "new2"), IsOk());
  EXPECT_THAT(ChildrenComplete(ctx_, d), IsOkAndHolds(false));
  EXPECT_THAT(CachedLookup(ctx_, d, "other"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
}

// Audit F1: a fill (read the backing filesystem, then record what it read)
// must not overwrite a newer mutation's result, nor cache data read while a
// mutation was changing it. These simulate the coroutine interleavings by
// running a fill's snapshot, a mutation's phases and the fill's commit in
// the problematic order; they prove the commit-time check, not that every
// caller uses it (the backing layer's fills all take the snapshot before
// their first syscall).
TEST_F(MetadataCacheTest, FillAfterACompletedMutationDoesNotOverwrite) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  // The fill snapshots, then (suspended in its statx) reads the old mode.
  CacheFill fill = BeginFill(ctx_);
  // Meanwhile a chmod runs start to finish: phase 1, the syscall, phase 3.
  {
    ASSERT_OK_AND_ASSIGN(Mutation chmod, BeginAttrChange(ctx_, f.id));
    chmod.End();
    CacheFill phase3 = BeginFill(ctx_);
    ASSERT_THAT(FillAttr(ctx_, phase3, f.id, Stx(30, S_IFREG | 0600, 2)),
                IsOkAndHolds(true));
  }
  // The stale fill commits: it must not overwrite the chmod's result.
  EXPECT_THAT(FillAttr(ctx_, fill, f.id, Stx(30, S_IFREG | 0644, 1)),
              IsOkAndHolds(false));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f.id));
  EXPECT_TRUE(attr.valid);
  EXPECT_EQ(attr.st.st_mode, S_IFREG | 0600);
  // Nor the xattrs, symlink target, or a single xattr.
  const std::vector<std::pair<std::string, std::string>> old = {
      {"user.a", "1"}};
  EXPECT_THAT(FillXattrs(ctx_, fill, f.id, old), IsOkAndHolds(false));
  EXPECT_THAT(FillXattr(ctx_, fill, f.id, "user.a", "1"), IsOkAndHolds(false));
  EXPECT_THAT(FillSymlink(ctx_, fill, f.id, "t"), IsOkAndHolds(false));
  EXPECT_THAT(GetXattr(ctx_, f.id, "user.a"), IsOkAndHolds(std::nullopt));
}

TEST_F(MetadataCacheTest, FillDuringAMutationDoesNotCache) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(31));
  ASSERT_OK_AND_ASSIGN(Mutation setxattr,
                       BeginXattrChange(ctx_, f.id, "user.k"));
  // A fill that starts and commits while the mutation is in flight.
  CacheFill during = BeginFill(ctx_);
  EXPECT_THAT(FillXattr(ctx_, during, f.id, "user.k", "old"),
              IsOkAndHolds(false));
  EXPECT_THAT(GetXattr(ctx_, f.id, "user.k"), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(FillAttr(ctx_, during, f.id, Stx(31, S_IFREG)),
              IsOkAndHolds(false));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f.id));
  EXPECT_FALSE(attr.valid);
  // Its phase 3 may write, since nothing else touched f.
  EXPECT_TRUE(setxattr.Owns(f.id));
  setxattr.End();
  EXPECT_FALSE(setxattr.Owns(f.id));
  // A fill that started during the mutation and commits after it ended
  // read possibly pre-syscall data: still not cached.
  EXPECT_THAT(FillAttr(ctx_, during, f.id, Stx(31, S_IFREG)),
              IsOkAndHolds(false));
  // Other inodes are unaffected.
  ASSERT_OK_AND_ASSIGN(UpsertResult g, Make(32));
  EXPECT_THAT(FillAttr(ctx_, during, g.id, Stx(32, S_IFREG)),
              IsOkAndHolds(true));
}

TEST_F(MetadataCacheTest, OverlappingMutationsDoNotOwnTheirPhase3) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(33));
  ASSERT_OK_AND_ASSIGN(Mutation first, BeginXattrChange(ctx_, f.id, "user.k"));
  ASSERT_OK_AND_ASSIGN(Mutation second, BeginAttrChange(ctx_, f.id));
  // `first`'s read-back predates `second`'s syscall; `second`'s phase 3
  // runs while `first` may still change f.
  EXPECT_FALSE(first.Owns(f.id));
  EXPECT_FALSE(second.Owns(f.id));
  first.End();
  EXPECT_FALSE(second.Owns(f.id)) << "first began before second's phase 1 "
                                     "and was in flight during it";
}

TEST_F(MetadataCacheTest, FillWithNoConcurrentMutationCaches) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(34));
  {
    // A mutation that ended before the fill's snapshot does not matter.
    ASSERT_OK_AND_ASSIGN(Mutation done, BeginAttrChange(ctx_, f.id));
  }
  CacheFill fill = BeginFill(ctx_);
  EXPECT_THAT(FillAttr(ctx_, fill, f.id, Stx(34, S_IFREG | 0640)),
              IsOkAndHolds(true));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f.id));
  EXPECT_TRUE(attr.valid);
  EXPECT_EQ(attr.st.st_mode, S_IFREG | 0640);
  const std::vector<std::pair<std::string, std::string>> xattrs = {
      {"user.a", "1"}};
  EXPECT_THAT(FillXattrs(ctx_, fill, f.id, xattrs), IsOkAndHolds(true));
  EXPECT_THAT(ListXattrs(ctx_, f.id),
              IsOkAndHolds(Optional(ElementsAre("user.a"))));
  EXPECT_THAT(FillXattr(ctx_, fill, f.id, "user.b", std::nullopt),
              IsOkAndHolds(true));
  EXPECT_THAT(FillSymlink(ctx_, fill, f.id, "t"), IsOkAndHolds(true));
}

// Dentries have explicit per-name states: phase 1 of a create marks just
// that name unknown, leaving the directory's other names -- including the
// ones known absent because the listing is complete -- as they were.
TEST_F(MetadataCacheTest, PhaseOneMarksOnlyItsOwnNameUnknown) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 20));
  ASSERT_OK_AND_ASSIGN(UpsertResult x, Make(21));
  ASSERT_THAT(LinkDentry(ctx_, d, "x", x.id), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, d, true), IsOk());

  ASSERT_THAT(BeginCreate(ctx_, d, "new"), IsOk());
  EXPECT_THAT(CachedLookup(ctx_, d, "new"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
  EXPECT_THAT(CachedLookup(ctx_, d, "other"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
  EXPECT_THAT(CachedLookup(ctx_, d, "x"), IsOkAndHolds(IsFoundAs(x.id)));
  // Not listable while "new" is unknown...
  EXPECT_THAT(IsDirComplete(ctx_, d), IsOkAndHolds(false));
  // ...and complete again once phase 3 resolves it, with nothing to
  // restore.
  ASSERT_THAT(SetNegative(ctx_, d, "new"), IsOk());
  EXPECT_THAT(IsDirComplete(ctx_, d), IsOkAndHolds(true));

  // Invalidating a child makes just its name unknown, too.
  ASSERT_THAT(InvalidateInode(ctx_, x.id), IsOk());
  EXPECT_THAT(CachedLookup(ctx_, d, "x"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kUnknown)));
  EXPECT_THAT(CachedLookup(ctx_, d, "other"),
              IsOkAndHolds(IsLookup(LookupResult::Kind::kNegative)));
}

// Audit-races F8: a readdir resumed from a cursor (a dentry rowid) must
// not see an unchanged name again because a mutation re-inserted its row
// with a new rowid: a rename over an existing name, or a failed rmdir
// (phase 1 marks the name unknown, the failure path resolves it again).
TEST_F(MetadataCacheTest, ListDirCursorSurvivesRenameOverAndFailedRemove) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(InodeId d, MakeDir(kRootInode, "d", 20));
  ASSERT_OK_AND_ASSIGN(UpsertResult a, Make(21));
  ASSERT_OK_AND_ASSIGN(UpsertResult b, Make(22));
  ASSERT_OK_AND_ASSIGN(UpsertResult c, Make(24));
  ASSERT_THAT(LinkDentry(ctx_, d, "a", a.id), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, d, "b", b.id), IsOk());
  ASSERT_OK_AND_ASSIGN(InodeId e, MakeDir(d, "e", 23));
  ASSERT_THAT(LinkDentry(ctx_, d, "c", c.id), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, d, true), IsOk());

  // A reader has listed up to and including "b".
  auto list_after = [&](int64_t cursor) {
    std::vector<std::string> names;
    EXPECT_THAT(ListDir(ctx_, d, cursor,
                        [&](std::string_view name, InodeId, int64_t) {
                          names.emplace_back(name);
                          return true;
                        }),
                IsOk());
    return names;
  };
  int64_t cursor = 0;
  ASSERT_THAT(ListDir(ctx_, d, 0,
                      [&](std::string_view name, InodeId, int64_t next) {
                        cursor = next;
                        return name != "b";
                      }),
              IsOk());
  ASSERT_THAT(list_after(cursor), ElementsAre("e", "c"));

  // rename(d/a, d/b) over the existing b: phase 1, then phase 3.
  ASSERT_THAT(BeginRename(ctx_, d, "a", d, "b", PlanOf(d, d, a.id, b.id)),
              IsOk());
  ASSERT_THAT(LinkDentry(ctx_, d, "b", a.id), IsOk());
  ASSERT_THAT(SetNegative(ctx_, d, "a"), IsOk());
  EXPECT_THAT(list_after(cursor), ElementsAre("e", "c"));

  // rmdir(d/e) failing (ENOTEMPTY): phase 1, then the name re-resolved.
  ASSERT_THAT(BeginRemove(ctx_, d, "e", e), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, d, "e", e), IsOk());
  EXPECT_THAT(list_after(cursor), ElementsAre("e", "c"));
}

// Audit-races "not a race": an inode generation of 0 means "could not be
// read" (ReadGeneration: no FS_IOC_GETVERSION, EACCES, ...), and
// VerifyBackingIdentity already treats it as "unknown, same object". So
// must UpsertInode: a transient failure to read the generation of an
// object cached with its real one must not split it into a new row (and
// ESTALE the old nodeid). The handle bytes still tell objects apart.
TEST_F(MetadataCacheTest, UnknownGenerationDoesNotSplitAnInode) {
  ASSERT_OK_AND_ASSIGN(UpsertResult first, Make(40, S_IFREG | 0644, 7));
  ASSERT_OK_AND_ASSIGN(UpsertResult again, Make(40, S_IFREG | 0644, 0));
  EXPECT_FALSE(again.created);
  EXPECT_EQ(again.id, first.id);
  EXPECT_THAT(GetAttr(ctx_, first.id), IsOk());
  // A different handle for the same inode number is still a different
  // (recycled) object, generation known or not.
  ASSERT_OK_AND_ASSIGN(
      UpsertResult other,
      UpsertInode(ctx_, BeginFill(ctx_), Handle("h40-recycled"),
                  Stx(40, S_IFREG), 0, StatOnDisk::kNotKnownToDiffer));
  EXPECT_TRUE(other.created);
  EXPECT_NE(other.id, first.id);
}

// The dirty set's statements fail with the statement's own error, which the
// operation that made them returns, and leave no half of a change that the
// operation made in one transaction: each failure here is a trigger that
// refuses the write, as a failing disk refuses a statement (the idiom of
// ARecoveryThatCannotForgetTheCapabilityIsUndone).

// A relinked object's row is made dirty, and when it cannot be, the relink
// fails (MarkDirty's statement, and ReinstateInode's use of it); the written
// hold that follows it is not taken.
TEST_F(MetadataCacheTest, ARelinkThatCannotMakeItsRowDirtyFails) {
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_dirty BEFORE INSERT ON "
                       "dirty BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  constexpr InodeId kRelinked = 777;
  constexpr uint32_t kFuseGeneration = 7;
  absl::Status status = ReinstateInode(
      ctx_, AnswerMark(ctx_.answers, kRelinked), kRelinked, kFuseGeneration,
      Handle("h777"), Stx(kRelinked, S_IFREG), 0, ReinstatedHold::kWritten);
  EXPECT_THAT(status.ToString(), HasSubstr("refused"));
  EXPECT_THAT(CountRows(db_, absl::StrCat("dirty WHERE inode = ", kRelinked)),
              IsOkAndHolds(0));
  EXPECT_THAT(CountRows(db_, "held_inodes"), IsOkAndHolds(0));
}

// A mutation that finds its rows durable raises what they need, and when
// that cannot be written the mutation is not begun: its row keeps what it
// needed.
TEST_F(MetadataCacheTest, AMutationRaisesItsRowsNeedsOrFailsWithoutBeginning) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  ASSERT_OK_AND_ASSIGN(UpsertResult g, Make(31));
  InodeId both[] = {f.id, g.id};
  ASSERT_THAT(
      BeginMutation(
          ctx_, both, [] { return absl::OkStatus(); }, DirtyNeeds::kChanged),
      IsOk());
  InodeId just_f[] = {f.id};
  ASSERT_THAT(
      BeginMutation(
          ctx_, just_f, [] { return absl::OkStatus(); }, DirtyNeeds::kWritten),
      IsOk());
  std::string changed =
      absl::StrCat(" AND needs = ", static_cast<int>(DirtyNeeds::kChanged));
  EXPECT_THAT(
      CountRows(db_, absl::StrCat("dirty WHERE inode = ", f.id, changed)),
      IsOkAndHolds(0))
      << "raised";

  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_raise BEFORE UPDATE ON "
                       "dirty BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  InodeId just_g[] = {g.id};
  absl::StatusOr<Mutation> raised = BeginMutation(
      ctx_, just_g, [] { return absl::OkStatus(); }, DirtyNeeds::kWritten);
  EXPECT_THAT(raised.status().ToString(), HasSubstr("refused"));
  EXPECT_EQ(ctx_.dirty.durable.at(g.id), DirtyNeeds::kChanged);
  EXPECT_THAT(
      CountRows(db_, absl::StrCat("dirty WHERE inode = ", g.id, changed)),
      IsOkAndHolds(1))
      << "kept what it needed";
}

// A file that a program has open for writing may be stored to with no request,
// so its row needs the file written out, whatever the change needs itself.
TEST_F(MetadataCacheTest, AChangeOfAFileOpenForWritingNeedsItWritten) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  absl::flat_hash_set<int64_t> open_for_write = {f.id};
  ctx_.open_for_write = &open_for_write;
  InodeId ids[] = {f.id};
  EXPECT_THAT(
      BeginMutation(
          ctx_, ids, [] { return absl::OkStatus(); }, DirtyNeeds::kChanged),
      IsOk());
  ctx_.open_for_write = nullptr;
  EXPECT_THAT(
      CountRows(db_, absl::StrCat("dirty WHERE needs = ",
                                  static_cast<int>(DirtyNeeds::kWritten))),
      IsOkAndHolds(1));
}

// A row that no sync point may clear hides none that one may, whichever way
// it is kept.
TEST_F(MetadataCacheTest, TheOldestDirtyRowIsFoundPastTheKeptOnes) {
  ASSERT_OK_AND_ASSIGN(UpsertResult kept, Make(30));
  ASSERT_OK_AND_ASSIGN(UpsertResult other, Make(31));
  ASSERT_THAT(MarkDirty(ctx_, {{kept.id}}), IsOk());
  ASSERT_THAT(MarkDirty(ctx_, {{other.id}}), IsOk());
  absl::flat_hash_set<int64_t> ids = {kept.id};
  for (auto keeping : {&Context::open_for_write, &Context::unmarked_holds}) {
    ctx_.*keeping = &ids;
    absl::StatusOr<OldestDirty> oldest = FindOldestDirty(ctx_);
    ctx_.*keeping = nullptr;
    ASSERT_THAT(oldest, IsOk());
    EXPECT_EQ(oldest->mutation, ctx_.dirty.seq);
  }
}

// What a start keeps of a failed write that nobody was told of: the errno only
// if SOURCE's superblock is the one that failed. And what a written file needs
// from then on: as much as a failed one if the daemon died, which may have
// been told of a failure and not marked it, and no more than any changed
// object after a boot.
TEST_F(MetadataCacheTest, AStartKeepsAFailureByHowTheLastRunEnded) {
  struct Case {
    LastRun last;
    bool same_instance;
    int untold;
    DirtyNeeds written_needs;
  };
  constexpr uint64_t kFirstIno = 100;  // chosen: no other row has it
  uint64_t ino = kFirstIno;
  for (const Case &c : {Case{.last = LastRun::kStopped,
                             .same_instance = true,
                             .untold = EIO,
                             .written_needs = DirtyNeeds::kWritten},
                        Case{.last = LastRun::kStopped,
                             .same_instance = false,
                             .untold = 0,
                             .written_needs = DirtyNeeds::kWritten},
                        Case{.last = LastRun::kDied,
                             .same_instance = true,
                             .untold = EIO,
                             .written_needs = DirtyNeeds::kFailed},
                        Case{.last = LastRun::kDied,
                             .same_instance = false,
                             .untold = 0,
                             .written_needs = DirtyNeeds::kFailed},
                        Case{.last = LastRun::kAnotherBoot,
                             .same_instance = false,
                             .untold = 0,
                             .written_needs = DirtyNeeds::kChanged}}) {
    SCOPED_TRACE(testing::Message() << "last " << static_cast<int>(c.last)
                                    << ", same " << c.same_instance);
    ASSERT_OK_AND_ASSIGN(UpsertResult failed, Make(ino++));
    ASSERT_OK_AND_ASSIGN(UpsertResult written, Make(ino++));
    ASSERT_THAT(MarkSyncFailed(ctx_, failed.id, EIO), IsOk());
    ASSERT_THAT(MarkDirty(ctx_, {{written.id}}, DirtyNeeds::kWritten), IsOk());
    ASSERT_THAT(ReviseNeeds(ctx_, c.last, c.same_instance), IsOk());
    EXPECT_EQ(UntoldWriteError(ctx_, failed.id), c.untold);
    ASSERT_OK_AND_ASSIGN(
        sqlite3::Statement * row,
        db_.Prepared("SELECT needs FROM dirty WHERE inode = ?"));
    ASSERT_THAT(row->BindAll(written.id), IsOk());
    std::vector<DirtyNeeds> needs;
    ASSERT_THAT(row->ForEachRow([&](sqlite3::Statement &r) {
      needs.push_back(static_cast<DirtyNeeds>(r.Column<int64_t>(0)));
      return absl::OkStatus();
    }),
                IsOk());
    EXPECT_THAT(needs, ElementsAre(c.written_needs));
  }
}

// The start of a write makes the attributes unknown, and when that cannot
// be written no mutation begins and no row is made dirty.
TEST_F(MetadataCacheTest, AWriteThatCannotMakeTheAttributesUnknownFails) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  ASSERT_THAT(SyncClear(), IsOk());
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_unknown BEFORE UPDATE ON "
                       "inodes WHEN NEW.attrs_valid = 0 BEGIN SELECT "
                       "RAISE(FAIL, 'refused'); END"),
              IsOk());
  absl::StatusOr<Mutation> begun = BeginWrites(ctx_, f.id, SideEffectXattrs{});
  EXPECT_THAT(begun.status().ToString(), HasSubstr("refused"));
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(IsEmpty()));
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, f.id));
  EXPECT_TRUE(attr.valid);
}

// Which rows a hidden name's file has is read before anything is marked.
TEST_F(MetadataCacheTest, AHiddenNameWhoseRowsCannotBeReadChangesNothing) {
  AssertMayWaitForDisk();
  // The statement can be refused as well as any step of it.
  ASSERT_THAT(db_.Exec("ALTER TABLE inodes RENAME COLUMN backing_ino TO moved"),
              IsOk());
  EXPECT_THAT(BeginHiddenNameChange(ctx_, {}, 30), Not(IsOk()));
  ASSERT_THAT(db_.Exec("ALTER TABLE inodes RENAME COLUMN moved TO backing_ino"),
              IsOk());
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  ASSERT_THAT(SyncClear(), IsOk());
  ASSERT_THAT(db_.Exec("ALTER TABLE inodes RENAME COLUMN backing_ino TO moved"),
              IsOk());
  EXPECT_THAT(MarkHiddenNameFound(ctx_, kRootInode, 30), Not(IsOk()));
  EXPECT_THAT(BeginHiddenNameChange(ctx_, {}, 30), Not(IsOk()));
  ASSERT_THAT(db_.Exec("ALTER TABLE inodes RENAME COLUMN moved TO backing_ino"),
              IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(IsEmpty()));
  EXPECT_FALSE(ctx_.dirty.any);
  EXPECT_THAT(MarkHiddenNameFound(ctx_, kRootInode, 30), IsOk());
  EXPECT_THAT(IsDirty(ctx_, f.id), IsOkAndHolds(true));
}

// A start that finds dead mounts alive makes the dead-open rows first, and
// when the rows cannot be made the recovery fails whole: the holds it took
// in the same transaction are not kept.
TEST_F(MetadataCacheTest, ARecoveryThatCannotMarkTheDeadOpenRowsIsUndone) {
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(30));
  InodeId ids[] = {f.id};
  ASSERT_THAT(MarkDirty(ctx_, ids), IsOk());
  ASSERT_THAT(db_.Exec("CREATE TEMP TRIGGER refuse_mark BEFORE UPDATE ON "
                       "dirty BEGIN SELECT RAISE(FAIL, 'refused'); END"),
              IsOk());
  absl::StatusOr<int64_t> recovered = RecoverDirty(ctx_, /*dead_open=*/true);
  EXPECT_THAT(recovered.status().ToString(), HasSubstr("refused"));
  EXPECT_THAT(CountRows(db_, "held_inodes"), IsOkAndHolds(0));
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(f.id)));
}

// What is kept by a nodeid alone, once the row went and a nodeid can come back
// (StartClean): the row that went had one generation, the new one has that or
// another.
class ANodeidComesBackTest : public MetadataCacheTest {
 protected:
  static constexpr int kError = 5;  // EIO

  void SetUp() override {
    MetadataCacheTest::SetUp();
    ASSERT_OK_AND_ASSIGN(UpsertResult made, Make(31));
    id_ = made.id;
    old_gen_ = made.fuse_gen;
    ASSERT_THAT(MarkSyncFailed(ctx_, id_, kError), IsOk());
  }
  uint32_t AnotherGen() const { return old_gen_ == 1 ? 2 : old_gen_ - 1; }
  absl::Status Clean(InodeId id, uint32_t fuse_gen) {
    return StartClean(ctx_, AnswerMark(ctx_.answers, id), id, fuse_gen);
  }

  InodeId id_ = 0;
  uint32_t old_gen_ = 0;
};

TEST_F(ANodeidComesBackTest, AnotherObjectHasNoneOfTheOldOnesFailure) {
  ASSERT_THAT(DeleteInode(ctx_, id_), IsOk());
  ASSERT_THAT(Clean(id_, AnotherGen()), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(IsEmpty()));
  uint64_t seen = 0;
  EXPECT_EQ(TellWriteError(ctx_, id_, seen), 0);
  // Its first mark is a row of its own, newer than a sync point that runs.
  SyncSnapshot sync = BeginSync(ctx_);
  InodeId ids[] = {id_};
  ASSERT_THAT(MarkDirty(ctx_, ids, DirtyNeeds::kCreated), IsOk());
  ASSERT_THAT(ClearDirty(ctx_, sync, {}), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(id_)));
  ASSERT_THAT(SyncClear(), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(IsEmpty()));
}

// Nor after a restart, when only the database knows of the failure.
TEST_F(ANodeidComesBackTest, AnotherObjectsRowDropsTheOldOnesMark) {
  auto insert = [&](uint32_t gen) {
    return db_.Exec(absl::StrCat(
        "INSERT INTO inodes (id, backing_ino, backing_gen, fuse_gen) VALUES (",
        id_, ", 31, 0, ", gen, ")"));
  };
  ASSERT_THAT(DeleteInode(ctx_, id_), IsOk());
  ASSERT_THAT(insert(old_gen_), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(id_)));
  ASSERT_THAT(DeleteInode(ctx_, id_), IsOk());
  ASSERT_THAT(insert(AnotherGen()), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(IsEmpty()));
}

// Its row was dropped and is read again: the program is still to be told.
TEST_F(ANodeidComesBackTest, TheSameObjectKeepsItsFailure) {
  ASSERT_THAT(DeleteInode(ctx_, id_), IsOk());
  ASSERT_THAT(Clean(id_, old_gen_), IsOk());
  ASSERT_THAT(SyncClear(), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(id_)));
  uint64_t seen = 0;
  EXPECT_EQ(TellWriteError(ctx_, id_, seen), kError);
}

// A cache that cannot be written forgets nothing.
TEST_F(ANodeidComesBackTest, AnotherObjectsRowIsNotMadeOverAMarkThatStays) {
  ASSERT_THAT(DeleteInode(ctx_, id_), IsOk());
  sqlite3_progress_handler(
      db_.Get(), 1, [](void *absl_nullable) { return 1; }, nullptr);
  absl::Status started = Clean(id_, AnotherGen());
  sqlite3_progress_handler(db_.Get(), 0, nullptr, nullptr);
  EXPECT_THAT(started, Not(IsOk()));
  uint64_t seen = 0;
  EXPECT_EQ(TellWriteError(ctx_, id_, seen), kError);
}

// A mark made while there was no row says nothing of whose it is, and stays.
TEST_F(ANodeidComesBackTest, AMarkOfNoRowStays) {
  ASSERT_THAT(DeleteInode(ctx_, id_), IsOk());
  ASSERT_THAT(Clean(id_, AnotherGen()), IsOk());
  ASSERT_THAT(MarkSyncFailed(ctx_, id_, kError), IsOk());
  ASSERT_THAT(Clean(id_, AnotherGen()), IsOk());
  EXPECT_THAT(ListDirty(ctx_), IsOkAndHolds(ElementsAre(id_)));
}

// So does a failure that the database has not taken yet.
TEST_F(ANodeidComesBackTest, AFailureNotYetRecordedStays) {
  ASSERT_OK_AND_ASSIGN(UpsertResult other, Make(32));
  ctx_.dirty.unrecorded_failures.insert(other.id);
  ASSERT_THAT(Clean(other.id, other.fuse_gen + 1), IsOk());
  EXPECT_TRUE(ctx_.dirty.unrecorded_failures.contains(other.id));
  ctx_.dirty.unrecorded_failures.clear();
}

// Only a nodeid that the kernel holds can be asked for once its row went, and
// only one made of the inode number comes back.
TEST_F(ANodeidComesBackTest, AGenerationIsKeptForWhatTheKernelHolds) {
  NoteHeldGeneration(ctx_, AnswerMark(ctx_.answers, id_), id_, old_gen_);
  ctx_.filesystem.handle_format = HandleFormat::kExt4;
  absl::Cleanup restore = [this] {
    ctx_.filesystem.handle_format = std::nullopt;
    ctx_.lookup_counts = nullptr;
  };
  NoteHeldGeneration(ctx_, AnswerMark(ctx_.answers, id_), id_, old_gen_);
  absl::flat_hash_map<int64_t, uint64_t> counts = {{id_ + 1, 1}};
  ctx_.lookup_counts = &counts;
  NoteHeldGeneration(ctx_, AnswerMark(ctx_.answers, id_), id_, old_gen_);
  EXPECT_TRUE(ctx_.held_generations.empty());
  // One with no row has none to keep.
  EXPECT_THAT(InvalidateInode(ctx_, id_ + 1),
              StatusIs(absl::StatusCode::kNotFound));
  EXPECT_TRUE(ctx_.held_generations.empty());
  counts[id_] = 1;
  ASSERT_THAT(InvalidateInode(ctx_, id_), IsOk());
  EXPECT_EQ(ctx_.held_generations.size(), 1U);
  EXPECT_EQ(ctx_.held_generations[id_], old_gen_);
}

constexpr uint64_t kUnnamedIno = 31;
constexpr mode_t kFile = S_IFREG | 0644;
constexpr mode_t kDirectory = S_IFDIR | 0755;

TEST_F(MetadataCacheTest, AHandleThatIsNoneOfTheFilesystemsMakesNoRow) {
  ctx_.filesystem.handle_format = HandleFormat::kExt4;
  absl::Status made = Make(kUnnamedIno).status();
  ctx_.filesystem.handle_format = std::nullopt;
  EXPECT_THAT(made, StatusIs(absl::StatusCode::kInvalidArgument));
}

// A directory's row is made only once it is known to be below SOURCE.
TEST_F(MetadataCacheTest, AttributesOfADirectoryAreKeptAmongUnnamedFiles) {
  ASSERT_OK_AND_ASSIGN(UpsertResult made, Make(kUnnamedIno, kDirectory));
  ctx_.unnamed_rows = true;
  ASSERT_THAT(ForgetSide(ctx_, made.id), IsOk());
  ASSERT_THAT(UpdateAttr(ctx_, made.id, Stx(kUnnamedIno, kDirectory)), IsOk());
  EXPECT_THAT(KnownOutside(ctx_, made.id), IsOkAndHolds(true));
}

// What a handle has reached may be outside SOURCE, and with no link left no
// name of it can show otherwise: its attributes are not kept.
TEST_F(MetadataCacheTest, AttributesOfAnUnnamedFileWithNoLinkAreNotKept) {
  ASSERT_OK_AND_ASSIGN(UpsertResult made, Make(kUnnamedIno));
  struct statx stx = Stx(kUnnamedIno, kFile);
  stx.stx_nlink = 0;
  ctx_.unnamed_rows = true;
  ASSERT_THAT(ForgetSide(ctx_, made.id), IsOk());
  ASSERT_THAT(UpdateAttr(ctx_, made.id, stx), IsOk());
  EXPECT_THAT(KnownOutside(ctx_, made.id), IsOkAndHolds(false));
  // Where every row has had a name they are.
  ctx_.unnamed_rows = false;
  ctx_.mountpoints.taken_out = true;
  ASSERT_THAT(UpdateAttr(ctx_, made.id, stx), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, made.id));
  EXPECT_TRUE(attr.valid);
}

// A name's own directory is known again only if it is the same one; on which
// side of the names a directory is, is asked again in either case.
TEST_F(ANodeidComesBackTest, OnlyTheSameDirectoryIsAtAMountpointsName) {
  ctx_.mountpoints.names.insert("mp");
  ASSERT_THAT(NoteInRoot(ctx_, "other", id_), IsOk());
  EXPECT_FALSE(ctx_.mountpoints.Covers(id_));
  ASSERT_THAT(NoteInRoot(ctx_, "mp", id_), IsOk());
  ctx_.mountpoints.outside.insert(id_);
  ctx_.mountpoints.below.insert(id_);
  ctx_.keeps_atime.insert(id_);
  ctx_.owner_is_mapped[id_] = true;
  ASSERT_THAT(Clean(id_, old_gen_), IsOk());
  EXPECT_TRUE(ctx_.mountpoints.Covers(id_));
  EXPECT_TRUE(ctx_.mountpoints.outside.empty());
  EXPECT_TRUE(ctx_.mountpoints.below.empty());
  EXPECT_TRUE(ctx_.keeps_atime.empty());
  EXPECT_TRUE(ctx_.owner_is_mapped.empty());
  ASSERT_THAT(Clean(id_, AnotherGen()), IsOk());
  EXPECT_FALSE(ctx_.mountpoints.Covers(id_));
}

// No proof: tried crux-llvm of RecordNamed, which writes through SQLite
// after CanFill; crux-llvm has no stand-in for the cache database or the
// fill guards.
TEST_F(MetadataCacheTest,
       RecordNamedAfterACompletedMutationLeavesAttributesUnknown) {
  AssertMayWaitForDisk();
  ASSERT_OK_AND_ASSIGN(UpsertResult made, Make(kUnnamedIno));
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "n", made.id), IsOk());
  ctx_.unnamed_rows = true;
  ASSERT_THAT(ForgetSide(ctx_, made.id), IsOk());
  CacheFill fill = BeginFill(ctx_);
  InodeId ids[] = {made.id};
  {
    ASSERT_OK_AND_ASSIGN(Mutation mutation, BeginMutation(ctx_, ids, [] {
                           return absl::OkStatus();
                         }));
  }
  struct statx stx = Stx(kUnnamedIno, kFile);
  stx.stx_nlink = 1;
  ASSERT_THAT(RecordNamed(ctx_, fill, made.id, stx), IsOk());
  ASSERT_OK_AND_ASSIGN(CachedAttr attr, GetAttr(ctx_, made.id));
  EXPECT_FALSE(attr.valid);
}

// Whether each transaction a call begins is durable (a kSync commit).
class TransactionLog final : public ProtocolEvents {
 public:
  void SqliteTransaction(bool durable) override { durable_.push_back(durable); }
  const std::vector<bool> &durable() const { return durable_; }

 private:
  std::vector<bool> durable_ = {};
};

// A recovery commits durably if and only if a dead connection lives: a dead
// holder may write from then on, and a power loss must not lose the marks that
// cover it (formal/dcfs_steps.tla, DeadOpenRow is committed durably).
TEST_F(MetadataCacheTest, ARecoveryCommitsDurablyOnlyWithDeadOpenRows) {
  ASSERT_OK_AND_ASSIGN(UpsertResult f, Make(31));
  InodeId ids[] = {f.id};
  ASSERT_THAT(MarkDirty(ctx_, ids), IsOk());
  TransactionLog plain;
  db_.set_observer(&plain);
  ASSERT_THAT(RecoverDirty(ctx_, /*dead_open=*/false), IsOk());
  TransactionLog dead_open;
  db_.set_observer(&dead_open);
  ASSERT_THAT(RecoverDirty(ctx_, /*dead_open=*/true), IsOk());
  db_.set_observer(nullptr);
  EXPECT_THAT(plain.durable(), Contains(false));
  EXPECT_THAT(plain.durable(), Not(Contains(true)));
  EXPECT_THAT(dead_open.durable(), Contains(true));
}

}  // namespace
}  // namespace dcfs
