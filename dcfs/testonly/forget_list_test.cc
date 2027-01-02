// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The forget list (forget_list.h, row F3116): every table and column of the
// schema has an entry; planted schemas and entries show each refusal; and each
// forget function leaves the cache claiming nothing about the row it forgot.
#include "dcfs/testonly/forget_list.h"

#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/sqlite.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/file_handle.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/subvolume.h"
#include "dcfs/testonly/fake_bookkeeping.h"
#include "dcfs/testonly/seeded_bitgen.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Optional;
using ::testing::SizeIs;

constexpr int64_t kSomeTime = 1'700'000'000;
constexpr uint32_t kSomeBlockSize = 512;
constexpr uint64_t kFileIno = 10;
constexpr uint64_t kLinkIno = 11;
constexpr uint64_t kDirIno = 12;
constexpr uint64_t kNeverIno = 13;
constexpr uint64_t kDroppedIno = 14;
constexpr uint64_t kStubIno = 31;
constexpr uint32_t kStubTree = 300;
constexpr mode_t kDirMode = S_IFDIR | 0755;

// What the check says of the product's list over a schema with `script`
// added, and of `kept` in place of the product's Kept entries.
absl::StatusOr<std::vector<std::string>> RefusalsOf(
    const std::string &script, std::span<const Kept> kept) {
  ASSIGN_OR_RETURN(sqlite3::Connection conn, OpenSchema(script));
  return CheckForgetList(conn, TheForgetList().forgettable, kept);
}

absl::StatusOr<std::vector<std::string>> Refusals(const std::string &script) {
  return RefusalsOf(script, TheForgetList().kept);
}

// The product's Kept entries and one more.
absl::StatusOr<std::vector<std::string>> RefusalsWith(Kept extra) {
  std::vector<Kept> kept = MakeForgetList().kept;
  kept.push_back(std::move(extra));
  return RefusalsOf("", kept);
}

// The check is green on the schema as it is.
TEST(ForgetListTest, EveryTableAndColumnOfTheSchemaHasAnEntry) {
  EXPECT_THAT(Refusals(""), IsOkAndHolds(IsEmpty()));
}

// A schema with a table or column the list does not know: the check is red
// there, and says what to do.
TEST(ForgetListTest, ATableWithNoEntryIsRefused) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> found,
                       Refusals("CREATE TABLE extra (x INTEGER) STRICT"));
  EXPECT_THAT(absl::StrJoin(found, "\n"), HasSubstr("extra.x has no entry"));
  EXPECT_THAT(absl::StrJoin(found, "\n"), HasSubstr("Add a Forgettable entry"));
  EXPECT_THAT(absl::StrJoin(found, "\n"), HasSubstr("a Kept entry"));
}

TEST(ForgetListTest, AColumnWithNoEntryIsRefused) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> found,
                       Refusals("ALTER TABLE inodes ADD COLUMN extra INTEGER"));
  ASSERT_EQ(found.size(), 1);
  EXPECT_THAT(found.front(), HasSubstr("inodes.extra has no entry"));
}

TEST(ForgetListTest, AnEntryForAColumnThatIsNotThereIsRefused) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> found,
                       RefusalsWith({.table = "inodes",
                                     .columns = {"no_such_column"},
                                     .predicate = "1",
                                     .reason = "planted",
                                     .harm = "planted"}));
  ASSERT_EQ(found.size(), 1);
  EXPECT_THAT(found.front(), HasSubstr("inodes.no_such_column"));
}

TEST(ForgetListTest, AnEntryForATableThatIsNotThereIsRefused) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> found,
                       RefusalsWith({.table = "no_such_table",
                                     .columns = {"x"},
                                     .predicate = "1",
                                     .reason = "planted",
                                     .harm = "planted"}));
  ASSERT_EQ(found.size(), 1);
  EXPECT_THAT(found.front(), HasSubstr("no_such_table"));
}

TEST(ForgetListTest, AnEmptyHarmIsRefused) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> found,
                       RefusalsWith({.table = "inodes",
                                     .columns = {"id"},
                                     .predicate = "1",
                                     .reason = "planted",
                                     .harm = ""}));
  ASSERT_EQ(found.size(), 1);
  EXPECT_THAT(found.front(), HasSubstr("empty harm"));
}

TEST(ForgetListTest, AnEmptyReasonIsRefused) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> found,
                       RefusalsWith({.table = "inodes",
                                     .columns = {"id"},
                                     .predicate = "1",
                                     .reason = "",
                                     .harm = "planted"}));
  ASSERT_EQ(found.size(), 1);
  EXPECT_THAT(found.front(), HasSubstr("empty reason"));
}

TEST(ForgetListTest, APredicateSqliteDoesNotPrepareIsRefused) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> found,
                       RefusalsWith({.table = "inodes",
                                     .columns = {"id"},
                                     .predicate = "no_such_column = 1",
                                     .reason = "planted",
                                     .harm = "planted"}));
  ASSERT_EQ(found.size(), 1);
  EXPECT_THAT(found.front(), HasSubstr("predicate SQLite does not prepare"));
}

TEST(ForgetListTest, AnEntryWithNoColumnOrFunctionIsRefused) {
  std::vector<Forgettable> forgettable;
  forgettable.push_back({.table = "inodes", .columns = {}, .forget = nullptr});
  ASSERT_OK_AND_ASSIGN(sqlite3::Connection conn, OpenSchema(""));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> found,
                       CheckForgetList(conn, forgettable, {}));
  EXPECT_THAT(absl::StrJoin(found, "\n"), HasSubstr("names no column"));
  EXPECT_THAT(absl::StrJoin(found, "\n"), HasSubstr("no forget function"));
}

// A cache of its own: the root's row and nothing else.
class ForgetFunctionTest : public testing::Test {
 protected:
  ForgetFunctionTest()
      : db_(sqlite3::ConnectionFactory{.path = ":memory:"}.Open().value()),
        ctx_{.db = db_, .mounts = mounts_, .rng = bitgen_} {
    EXPECT_THAT(Migrate(db_, RootIdentity{.backing_ino = 2, .backing_gen = 0}),
                IsOk());
  }

  static struct statx Stx(uint64_t ino, mode_t mode) {
    struct statx stx{};
    stx.stx_mask = STATX_BASIC_STATS;
    stx.stx_ino = ino;
    stx.stx_mode = static_cast<uint16_t>(mode);
    stx.stx_nlink = 1;
    stx.stx_blksize = kSomeBlockSize;
    stx.stx_atime = {.tv_sec = kSomeTime, .tv_nsec = 0, .__reserved = 0};
    stx.stx_mtime = stx.stx_atime;
    stx.stx_ctime = stx.stx_atime;
    return stx;
  }

  // A row of backing inode `ino`, linked at `name` of the root.
  absl::StatusOr<InodeId> Make(uint64_t ino, mode_t mode,
                               std::string_view name) {
    FileHandle handle{.handle_type = 1,
                      .bytes = {static_cast<uint8_t>(ino), 0, 0, 0}};
    ASSIGN_OR_RETURN(UpsertResult made,
                     UpsertInode(ctx_, BeginFill(ctx_), handle, Stx(ino, mode),
                                 1, StatOnDisk::kNotKnownToDiffer));
    RETURN_IF_ERROR(LinkDentry(ctx_, kRootInode, name, made.id));
    return made.id;
  }

  // What the cache says of (root, name).
  LookupResult::Kind Reads(std::string_view name) {
    return CachedLookup(ctx_, kRootInode, name).value().kind;
  }

  sqlite3::Connection db_;
  MountFds mounts_;
  absl::BitGen bitgen_ = SeededBitGen();
  Context ctx_;
};

using Kind = LookupResult::Kind;

// The name reads unknown, not absent, and the directory claims no more than it
// did, whatever the name was.
TEST_F(ForgetFunctionTest, ForgetDentryOfAPresentNameMakesItUnknown) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(kFileIno, S_IFREG | 0644, "f"));
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, true), IsOk());
  ASSERT_THAT(CachedLookup(ctx_, kRootInode, "f").value().id, Eq(f));
  ASSERT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(true));
  ASSERT_THAT(ForgetDentry(ctx_, {.inode = kRootInode, .name = "f"}), IsOk());
  EXPECT_THAT(Reads("f"), Eq(Kind::kUnknown));
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(false));
}

TEST_F(ForgetFunctionTest, ForgetDentryOfAnAbsentNameMakesItUnknown) {
  ASSERT_THAT(SetNegative(ctx_, kRootInode, "n"), IsOk());
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, true), IsOk());
  ASSERT_THAT(Reads("n"), Eq(Kind::kNegative));
  ASSERT_THAT(ForgetDentry(ctx_, {.inode = kRootInode, .name = "n"}), IsOk());
  EXPECT_THAT(Reads("n"), Eq(Kind::kUnknown));
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(false));
}

// A name with no row is absent while the listing is complete: forgetting the
// listing makes it unknown.
TEST_F(ForgetFunctionTest, ForgetListingMakesEveryNameWithNoRowUnknown) {
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, true), IsOk());
  ASSERT_THAT(Reads("nothing"), Eq(Kind::kNegative));
  ASSERT_THAT(ForgetListing(ctx_, {.inode = kRootInode}), IsOk());
  EXPECT_THAT(Reads("nothing"), Eq(Kind::kUnknown));
  EXPECT_THAT(ChildrenComplete(ctx_, kRootInode), IsOkAndHolds(false));
}

// A refused name is never absent, and its stub stays answerable for a kernel
// that holds the nodeid.
TEST_F(ForgetFunctionTest, ForgetDentryOfARefusedNameKeepsItsStub) {
  SubvolumeIdentity identity{.nodeid = kSubvolumeNodeidBase + kStubTree,
                             .generation = kStubTree};
  ASSERT_OK_AND_ASSIGN(InodeId stub,
                       SetRefused(ctx_, kRootInode, "sub",
                                  Stx(kStubIno, S_IFDIR | 0755), identity));
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, true), IsOk());
  ASSERT_THAT(Reads("sub"), Eq(Kind::kRefused));
  ASSERT_THAT(ForgetDentry(ctx_, {.inode = kRootInode, .name = "sub"}), IsOk());
  EXPECT_THAT(Reads("sub"), Eq(Kind::kUnknown));
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(false));
  EXPECT_THAT(GetSubvolume(ctx_, stub), IsOk());
}

TEST_F(ForgetFunctionTest, ForgetDentryOfAnUnknownNameLeavesItUnknown) {
  ASSERT_THAT(Reads("never"), Eq(Kind::kUnknown));
  EXPECT_THAT(ForgetDentry(ctx_, {.inode = kRootInode, .name = "never"}),
              IsOk());
  EXPECT_THAT(Reads("never"), Eq(Kind::kUnknown));
}

// The row goes, and the names that led to it read unknown, not absent.
TEST_F(ForgetFunctionTest, ForgetInodeRowForgetsTheRowAndItsNames) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(kFileIno, S_IFREG | 0644, "f"));
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, true), IsOk());
  ASSERT_THAT(GetAttr(ctx_, f), IsOk());
  ASSERT_THAT(ForgetInodeRow(ctx_, {.inode = f}), IsOk());
  EXPECT_THAT(GetAttr(ctx_, f), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(Reads("f"), Eq(Kind::kUnknown));
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(false));
}

// A program that is reading the directory goes on from a cursor: a name that is
// forgotten and found again keeps its place, so that it does not come twice.
TEST_F(ForgetFunctionTest, ForgetDentryKeepsTheNamesPlaceInAListing) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(kFileIno, S_IFREG | 0644, "f"));
  ASSERT_THAT(Make(kLinkIno, S_IFREG | 0644, "g"), IsOk());
  auto names_in_order = [&]() -> absl::StatusOr<std::vector<std::string>> {
    std::vector<std::string> names;
    RETURN_IF_ERROR(ListDir(
        ctx_, kRootInode, 0,
        [&](std::string_view name, InodeId, int64_t) -> absl::StatusOr<bool> {
          names.emplace_back(name);
          return true;
        }));
    return names;
  };
  ASSERT_THAT(names_in_order(), IsOkAndHolds(ElementsAre("f", "g")));
  ASSERT_THAT(ForgetDentry(ctx_, {.inode = kRootInode, .name = "f"}), IsOk());
  ASSERT_THAT(LinkDentry(ctx_, kRootInode, "f", f), IsOk());
  EXPECT_THAT(names_in_order(), IsOkAndHolds(ElementsAre("f", "g")));
}

TEST_F(ForgetFunctionTest, ForgetSymlinkForgetsTheTargetAlone) {
  ASSERT_OK_AND_ASSIGN(InodeId l, Make(kLinkIno, S_IFLNK | 0777, "l"));
  ASSERT_THAT(SetSymlink(ctx_, l, "target"), IsOk());
  ASSERT_THAT(ForgetSymlink(ctx_, {.inode = l}), IsOk());
  EXPECT_THAT(CachedReadlink(ctx_, l), StatusIs(absl::StatusCode::kNotFound));
  EXPECT_THAT(GetAttr(ctx_, l), IsOk());
}

TEST_F(ForgetFunctionTest, ADirtyRowIsKeptWithItsInodeOrAFailure) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(kFileIno, S_IFREG | 0644, "f"));
  InodeId dirty[] = {f};
  ASSERT_THAT(MarkDirty(ctx_, dirty), IsOk());
  std::string kept_dirty = "SELECT COUNT(*) FROM dirty WHERE 0";
  for (const Kept &entry : TheForgetList().kept) {
    if (entry.table != "dirty") continue;
    absl::StrAppend(&kept_dirty, " OR (", entry.predicate, ")");
  }
  auto kept = [&]() -> absl::StatusOr<int64_t> {
    ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db_.Prepared(kept_dirty));
    RETURN_IF_ERROR(stmt->Step().status());
    int64_t count = stmt->Column<int64_t>(0);
    RETURN_IF_ERROR(stmt->Reset());
    return count;
  };
  EXPECT_THAT(kept(), IsOkAndHolds(1));
  // Its object is gone: nothing is cached that a power loss could make wrong.
  ASSERT_THAT(InvalidateInode(ctx_, f), IsOk());
  EXPECT_THAT(kept(), IsOkAndHolds(0));
  ASSERT_THAT(db_.ExecScript("UPDATE dirty SET needs = 3"), IsOk());
  EXPECT_THAT(kept(), IsOkAndHolds(1));
  ASSERT_THAT(ForgetDirtyRow(ctx_, {.inode = f}), IsOk());
  EXPECT_THAT(CountDirtyRows(ctx_), IsOkAndHolds(0));
}

// A directory's or symlink's access time is stamped by dcfs itself (a listing,
// a read of a link) and the backing does not have it: a row with a mode of
// either kind and a stamp is kept from ForgetInodeRow, whether its attributes
// are valid or unknown, and ForgetAttrs is not stopped. A row never filled,
// and one whose stamp DropAtimeStamp took (it holds its marker), have none.
TEST_F(ForgetFunctionTest, AStampedDirectoryOrSymlinkKeepsItsRowAFileDoesNot) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(kFileIno, S_IFREG | 0644, "f"));
  ASSERT_OK_AND_ASSIGN(InodeId l, Make(kLinkIno, S_IFLNK | 0777, "l"));
  ASSERT_OK_AND_ASSIGN(InodeId d, Make(kDirIno, S_IFDIR | 0755, "d"));
  ASSERT_OK_AND_ASSIGN(InodeId never, Make(kNeverIno, S_IFDIR | 0755, "n"));
  ASSERT_OK_AND_ASSIGN(InodeId dropped, Make(kDroppedIno, S_IFDIR | 0755, "x"));
  ASSERT_THAT(db_.ExecScript(absl::StrCat(
                  "UPDATE inodes SET attrs_valid = 0, mode = NULL, "
                  "atime_s = NULL, atime_ns = NULL, mtime_s = NULL, "
                  "mtime_ns = NULL, ctime_s = NULL, ctime_ns = NULL "
                  "WHERE id = ",
                  never)),
              IsOk());
  ASSERT_THAT(ForgetAttrs(ctx_, {.inode = dropped}), IsOk());
  ASSERT_THAT(DropAtimeStamp(ctx_, dropped), IsOk());
  const Kept *stamped = nullptr;
  for (const Kept &entry : TheForgetList().kept) {
    if (entry.table == "inodes" &&
        absl::StrContains(entry.reason, "stamps the access time")) {
      stamped = &entry;
    }
  }
  ASSERT_NE(stamped, nullptr);
  EXPECT_THAT(stamped->columns, ElementsAre("id"));
  EXPECT_EQ(stamped->held, nullptr);
  auto kept = [&](InodeId id) -> absl::StatusOr<int64_t> {
    ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                     db_.Prepared(absl::StrCat("SELECT COUNT(*) FROM inodes "
                                               "WHERE id = ?1 AND (",
                                               stamped->predicate, ")")));
    RETURN_IF_ERROR(stmt->Bind(1, id));
    RETURN_IF_ERROR(stmt->Step().status());
    int64_t count = stmt->Column<int64_t>(0);
    RETURN_IF_ERROR(stmt->Reset());
    return count;
  };
  EXPECT_THAT(kept(d), IsOkAndHolds(1)) << "valid";
  EXPECT_THAT(kept(l), IsOkAndHolds(1)) << "valid symlink";
  EXPECT_THAT(kept(f), IsOkAndHolds(0)) << "a file";
  EXPECT_THAT(kept(never), IsOkAndHolds(0)) << "never filled";
  EXPECT_THAT(kept(dropped), IsOkAndHolds(0)) << "stamp dropped";
  // Unknown, with the stamp the forget left: the one that this entry is for.
  ASSERT_THAT(ForgetAttrs(ctx_, {.inode = d}), IsOk());
  EXPECT_THAT(kept(d), IsOkAndHolds(1)) << "unknown with a stamp";
}

// Each fact of the one row goes to what makes a start or a sweep do more.
TEST_F(ForgetFunctionTest, TheCacheStateFactsGoToTheSafeSide) {
  ASSERT_THAT(SetCleanShutdown(db_, true), IsOk());
  ASSERT_THAT(SetSyncOwed(db_, false), IsOk());
  ASSERT_THAT(db_.Exec("UPDATE cache_state SET closed_mountpoints = '1'"),
              IsOk());
  ASSERT_THAT(SetSourceIdMap(db_, ""), IsOk());
  ASSERT_OK_AND_ASSIGN(int64_t dropped, GetSubvolumeRowsDropped(ctx_));
  ASSERT_THAT(ForgetCleanShutdown(ctx_, {}), IsOk());
  ASSERT_THAT(ForgetSynced(ctx_, {}), IsOk());
  ASSERT_THAT(ForgetClosedMountpoints(ctx_, {}), IsOk());
  ASSERT_THAT(ForgetIdMap(ctx_, {}), IsOk());
  ASSERT_THAT(ForgetPinSweep(ctx_, {}), IsOk());
  EXPECT_THAT(GetCleanShutdown(db_), IsOkAndHolds(false));
  EXPECT_THAT(GetSyncOwed(db_), IsOkAndHolds(true));
  EXPECT_THAT(GetSourceIdMap(db_), IsOkAndHolds(std::nullopt));
  // The old value is not there: the update finds no row of it.
  ASSERT_THAT(
      db_.Exec("DELETE FROM cache_state WHERE closed_mountpoints = '1'"),
      IsOk());
  EXPECT_EQ(db_.Changes(), 0);
  EXPECT_THAT(GetSubvolumeRowsDropped(ctx_), IsOkAndHolds(dropped + 1));
}

// The first placeholder's id again: harmless with none there, which is what the
// Kept entry asks.
TEST_F(ForgetFunctionTest, ForgetLastPlaceholderHandsOutTheFirstIdAgain) {
  auto refuse = [&](std::string_view name) {
    return SetRefused(ctx_, kRootInode, name, Stx(kStubIno, kDirMode),
                      Placeholder{});
  };
  ASSERT_THAT(refuse("one"), IsOkAndHolds(kFirstPlaceholderStub));
  ASSERT_THAT(refuse("two"), IsOkAndHolds(kFirstPlaceholderStub + 1));
  ASSERT_THAT(ForgetLastPlaceholder(ctx_, {}), IsOk());
  EXPECT_THAT(refuse("three"), IsOkAndHolds(kFirstPlaceholderStub));
}

// The product's Kept entry of `table` that asks the daemon.
const Kept &HeldEntry(std::string_view table) {
  return *std::ranges::find_if(TheForgetList().kept, [&](const Kept &entry) {
    return entry.table == table && entry.held != nullptr;
  });
}

TEST_F(ForgetFunctionTest, AnInodeRowIsHeldWhileTheKernelHasALookupOfIt) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(kFileIno, S_IFREG | 0644, "f"));
  ASSERT_OK_AND_ASSIGN(InodeId l, Make(kLinkIno, S_IFLNK | 0777, "l"));
  const HeldFn &held = HeldEntry("inodes").held;
  FakeBookkeeping fs;
  EXPECT_THAT(held(ctx_, fs, {.inode = f}), IsOkAndHolds(false));
  fs.lookups[f] = 1;
  EXPECT_THAT(held(ctx_, fs, {.inode = f}), IsOkAndHolds(true));
  EXPECT_THAT(held(ctx_, fs, {.inode = l}), IsOkAndHolds(false));
  // Never counted, and held.
  EXPECT_THAT(held(ctx_, fs, {.inode = kRootInode}), IsOkAndHolds(true));
}

// The row's key is its parent and name; what the kernel holds is its id.
TEST_F(ForgetFunctionTest, AStubsRowIsHeldWhileTheKernelHasALookupOfItsId) {
  ASSERT_OK_AND_ASSIGN(
      InodeId one, SetRefused(ctx_, kRootInode, "one", Stx(kStubIno, kDirMode),
                              Placeholder{}));
  ASSERT_THAT(SetRefused(ctx_, kRootInode, "two", Stx(kStubIno, kDirMode),
                         Placeholder{}),
              IsOk());
  const HeldFn &held = HeldEntry("subvolumes").held;
  RowKey key_one{.inode = kRootInode, .name = "one"};
  RowKey key_two{.inode = kRootInode, .name = "two"};
  RowKey key_none{.inode = kRootInode, .name = "none"};
  FakeBookkeeping fs;
  EXPECT_THAT(held(ctx_, fs, key_one), IsOkAndHolds(false));
  fs.lookups[one] = 1;
  EXPECT_THAT(held(ctx_, fs, key_one), IsOkAndHolds(true));
  EXPECT_THAT(held(ctx_, fs, key_two), IsOkAndHolds(false));
  EXPECT_THAT(held(ctx_, fs, key_none), IsOkAndHolds(false));
}

TEST_F(ForgetFunctionTest, ThePlaceholdersNumberIsHeldWithAnyPlaceholder) {
  const HeldFn &held = HeldEntry("cache_state").held;
  FakeBookkeeping fs;
  EXPECT_THAT(held(ctx_, fs, {}), IsOkAndHolds(false));
  // An inode, and the last id below the placeholders', a subvolume's.
  fs.lookups[kRootInode + 1] = 1;
  fs.lookups[kFirstPlaceholderStub - 1] = 1;
  EXPECT_THAT(held(ctx_, fs, {}), IsOkAndHolds(false));
  // No row has this id.
  fs.lookups[kFirstPlaceholderStub] = 1;
  EXPECT_THAT(held(ctx_, fs, {}), IsOkAndHolds(true));
}

// The copy is gone, the hold stays.
TEST_F(ForgetFunctionTest, ForgetHeldCopyKeepsTheHold) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(kFileIno, S_IFREG | 0644, "f"));
  ASSERT_THAT(HoldInode(ctx_, f), IsOk());
  ASSERT_OK_AND_ASSIGN(std::optional<CachedAttr> copy, HeldCopy(ctx_, f));
  ASSERT_THAT(copy, Optional(Field(&CachedAttr::valid, true)));
  ASSERT_THAT(ForgetHeldCopy(ctx_, {.inode = f}), IsOk());
  EXPECT_THAT(HeldCopy(ctx_, f),
              IsOkAndHolds(Optional(Field(&CachedAttr::valid, false))));
  EXPECT_THAT(ListHeld(ctx_), IsOkAndHolds(SizeIs(1)));
}

// A symlink's target goes with its inode row.
TEST_F(ForgetFunctionTest, ForgetInodeRowForgetsASymlinksTarget) {
  ASSERT_OK_AND_ASSIGN(InodeId l, Make(kLinkIno, S_IFLNK | 0777, "l"));
  ASSERT_THAT(SetSymlink(ctx_, l, "target"), IsOk());
  ASSERT_THAT(CachedReadlink(ctx_, l), IsOkAndHolds("target"));
  ASSERT_THAT(ForgetInodeRow(ctx_, {.inode = l}), IsOk());
  EXPECT_THAT(CachedReadlink(ctx_, l), StatusIs(absl::StatusCode::kNotFound));
}

// The row stays; what it says is no longer current.
TEST_F(ForgetFunctionTest, ForgetAttrsMakesTheAttributesNotCurrent) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(kFileIno, S_IFREG | 0644, "f"));
  ASSERT_TRUE(GetAttr(ctx_, f).value().valid);
  ASSERT_THAT(ForgetAttrs(ctx_, {.inode = f}), IsOk());
  EXPECT_FALSE(GetAttr(ctx_, f).value().valid);
}

// A name the set no longer lists reads unknown, not absent, and so does the
// whole set.
TEST_F(ForgetFunctionTest, ForgetXattrSetMakesEveryNameUnknown) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(kFileIno, S_IFREG | 0644, "f"));
  std::vector<std::pair<std::string, std::string>> one = {{"user.a", "1"}};
  ASSERT_THAT(ReplaceXattrs(ctx_, f, one), IsOk());
  ASSERT_THAT(GetXattr(ctx_, f, "user.a"),
              IsOkAndHolds(std::optional<std::string>("1")));
  ASSERT_THAT(GetXattr(ctx_, f, "user.none"),
              StatusIs(absl::StatusCode::kNotFound));
  ASSERT_THAT(ForgetXattrSet(ctx_, {.inode = f}), IsOk());
  EXPECT_THAT(GetXattr(ctx_, f, "user.a"),
              IsOkAndHolds(std::optional<std::string>()));
  EXPECT_THAT(GetXattr(ctx_, f, "user.none"),
              IsOkAndHolds(std::optional<std::string>()));
  EXPECT_THAT(ListXattrs(ctx_, f),
              IsOkAndHolds(std::optional<std::vector<std::string>>()));
}

// One name goes to unknown, whether it was present or absent, and the rest of
// the set stays known; the set is not listed whole any more.
TEST_F(ForgetFunctionTest, ForgetXattrNameMakesOnlyThatNameUnknown) {
  ASSERT_OK_AND_ASSIGN(InodeId f, Make(kFileIno, S_IFREG | 0644, "f"));
  std::vector<std::pair<std::string, std::string>> two = {{"user.a", "1"},
                                                          {"user.b", "2"}};
  ASSERT_THAT(ReplaceXattrs(ctx_, f, two), IsOk());
  ASSERT_THAT(ForgetXattrName(ctx_, {.inode = f, .name = "user.a"}), IsOk());
  ASSERT_THAT(ForgetXattrName(ctx_, {.inode = f, .name = "user.none"}), IsOk());
  EXPECT_THAT(GetXattr(ctx_, f, "user.a"),
              IsOkAndHolds(std::optional<std::string>()));
  EXPECT_THAT(GetXattr(ctx_, f, "user.none"),
              IsOkAndHolds(std::optional<std::string>()));
  EXPECT_THAT(GetXattr(ctx_, f, "user.b"),
              IsOkAndHolds(std::optional<std::string>("2")));
  EXPECT_THAT(ListXattrs(ctx_, f),
              IsOkAndHolds(std::optional<std::vector<std::string>>()));
}

}  // namespace
}  // namespace dcfs
