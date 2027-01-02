// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which row of a backing inode number is the same object as a probe
// (FindMatchingRows, in dcfs/metadata_cache.cc, which stays in its
// namespace): a table of every combination, through RowOfBackingObject and
// UpsertInode, against the specification written here as a plain function; and
// a search over the sequences of UpsertInode calls for a way to a cache with
// two rows that a probe matches both of.
#include <linux/stat.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/sqlite.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/change_clock.h"
#include "dcfs/context.h"
#include "dcfs/file_handle.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/testonly/seeded_bitgen.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;
using ::testing::Eq;
using ::testing::Optional;

// The specification, as Product states it: a row stored for a backing inode
// number is the same object as a probe's (the generation, handle and birth
// time of what the backing filesystem reports for that number) only if
//  - the generations agree, or one is unknown (0), AND
//  - the stored handle, if there is one, is the probe's (its type and its
//    bytes; a stored type out of an int's range matches nothing), AND
//  - the birth times agree: both known and equal, or one of them unknown.
// RowOfBackingObject says which row that is; UpsertInode updates it, or, if no
// row is, invalidates all of them and makes a new row.

constexpr size_t kMostSteps = 4;  // the longest sequence of steps run
constexpr size_t kOneRow = 1;
constexpr size_t kTwoRows = 2;
constexpr uint64_t kRootIno = 2;
constexpr uint64_t kObjectIno = 7;
constexpr uint64_t kFarOffIno = 9;
constexpr int64_t kOutOfRangeType = (int64_t{1} << 32) + 1;
constexpr int64_t kEarlier = 100;
constexpr int64_t kLater = 200;
// The times and sizes of the statx of an object: any, the same for all.
constexpr int64_t kSomeTime = 1'700'000'000;
constexpr uint32_t kSomeNumber = 3;
constexpr uint32_t kSomeBlockSize = 512;
constexpr uint16_t kSomeMode = S_IFREG | 0644;

struct Handled {
  int64_t type = 0;
  std::string bytes;
  friend bool operator==(const Handled &, const Handled &) = default;
};

struct StoredObject {
  uint64_t gen = 0;
  std::optional<Handled> handle;
  std::optional<int64_t> btime;
};

struct ProbedObject {
  uint64_t gen = 0;
  Handled handle;
  std::optional<int64_t> btime;
};

// The specification as a plain function.
bool IsSameObject(const StoredObject &stored, const ProbedObject &probe) {
  bool generations =
      stored.gen == probe.gen || stored.gen == 0 || probe.gen == 0;
  bool handles = !stored.handle.has_value() || *stored.handle == probe.handle;
  bool times = !stored.btime.has_value() || !probe.btime.has_value() ||
               *stored.btime == *probe.btime;
  return generations && handles && times;
}

std::vector<uint64_t> Generations() { return {0, 1, 2}; }

std::vector<std::optional<int64_t>> BirthTimes() {
  return {std::nullopt, kEarlier, kLater};
}

// Every row a number can have stored: three generations, a handle of none,
// two of one type, one of another and one of a type out of an int's range,
// and a birth time unknown or one of two.
std::vector<StoredObject> StoredObjects() {
  std::vector<StoredObject> all;
  std::vector<std::optional<Handled>> handles = {
      std::nullopt, Handled{.type = 1, .bytes = "x"},
      Handled{.type = 1, .bytes = "y"}, Handled{.type = 2, .bytes = "x"},
      Handled{.type = kOutOfRangeType, .bytes = "x"}};
  for (uint64_t gen : Generations()) {
    for (const std::optional<Handled> &handle : handles) {
      for (std::optional<int64_t> btime : BirthTimes()) {
        StoredObject stored;
        stored.gen = gen;
        stored.handle = handle;
        stored.btime = btime;
        all.push_back(std::move(stored));
      }
    }
  }
  return all;
}

// Every probe: the same generations and birth times, a handle of one of the
// two types (a probe's type is an int).
std::vector<ProbedObject> ProbedObjects() {
  std::vector<ProbedObject> all;
  for (uint64_t gen : Generations()) {
    for (const Handled &handle :
         {Handled{.type = 1, .bytes = "x"}, Handled{.type = 1, .bytes = "y"},
          Handled{.type = 2, .bytes = "x"}}) {
      for (std::optional<int64_t> btime : BirthTimes()) {
        all.push_back(
            ProbedObject{.gen = gen, .handle = handle, .btime = btime});
      }
    }
  }
  return all;
}

FileHandle HandleOf(const Handled &handle) {
  return FileHandle{
      .handle_type = static_cast<int>(handle.type),
      .bytes = std::vector<uint8_t>(handle.bytes.begin(), handle.bytes.end())};
}

// The statx of a regular file `ino` that reports `btime`, or none.
struct statx StxWithBtime(uint64_t ino, std::optional<int64_t> btime) {
  struct statx stx{};
  stx.stx_mask = STATX_BASIC_STATS;
  stx.stx_ino = ino;
  stx.stx_mode = kSomeMode;
  stx.stx_nlink = kSomeNumber;
  stx.stx_blksize = kSomeBlockSize;
  stx.stx_atime = {.tv_sec = kSomeTime, .tv_nsec = 0, .__reserved = 0};
  stx.stx_mtime = stx.stx_atime;
  stx.stx_ctime = stx.stx_atime;
  if (btime.has_value()) {
    stx.stx_mask |= STATX_BTIME;
    stx.stx_btime = {.tv_sec = *btime, .tv_nsec = 0, .__reserved = 0};
  }
  return stx;
}

// A cache of its own: the root's row and nothing else.
class FreshCache {
 public:
  FreshCache()
      : db_(sqlite3::ConnectionFactory{.path = ":memory:"}.Open().value()),
        ctx_{.db = db_, .mounts = mounts_, .rng = bitgen_} {
    EXPECT_THAT(Migrate(db_, RootIdentity{.backing_ino = kRootIno,
                                          .backing_gen = 0,
                                          .btime = std::nullopt}),
                IsOk());
  }
  FreshCache(const FreshCache &) = delete;
  FreshCache &operator=(const FreshCache &) = delete;
  FreshCache(FreshCache &&) = delete;
  FreshCache &operator=(FreshCache &&) = delete;
  ~FreshCache() = default;

  Context &ctx() { return ctx_; }

  // The row of `stored` for `ino`, through UpsertInode and then as the
  // object's handle and generation say, by hand where UpsertInode cannot make
  // it: no handle, a type out of an int's range.
  absl::StatusOr<InodeId> Store(uint64_t ino, const StoredObject &stored) {
    Handled handle = stored.handle.value_or(Handled{.type = 1, .bytes = "x"});
    Handled given = handle;
    if (handle.type == kOutOfRangeType) {
      given.type = 1;
    }
    ASSIGN_OR_RETURN(UpsertResult made,
                     UpsertInode(ctx_, BeginFill(ctx_), HandleOf(given),
                                 StxWithBtime(ino, stored.btime), stored.gen,
                                 StatOnDisk::kNotKnownToDiffer));
    if (handle.type == kOutOfRangeType) {
      RETURN_IF_ERROR(SetHandle(made.id, handle));
    } else if (!stored.handle.has_value()) {
      RETURN_IF_ERROR(DropHandle(made.id));
    }
    return made.id;
  }

  // Row `id` made another number's and generation's, by hand: a second row
  // of one number, which UpsertInode never makes.
  absl::Status Renumber(InodeId id, uint64_t ino, uint64_t gen) {
    ASSIGN_OR_RETURN(sqlite3::Statement * update,
                     db_.Prepared("UPDATE inodes SET backing_ino = ?, "
                                  "backing_gen = ? WHERE id = ?"));
    RETURN_IF_ERROR(update->Bind(1, ino));
    RETURN_IF_ERROR(update->Bind(2, gen));
    RETURN_IF_ERROR(update->Bind(3, id));
    return update->ExecuteOnce();
  }

  // The rows of `ino` as they are stored: id, and what identifies them.
  absl::StatusOr<std::vector<std::pair<InodeId, StoredObject>>> Rows(
      uint64_t ino) {
    ASSIGN_OR_RETURN(
        sqlite3::Statement * rows,
        db_.Prepared("SELECT id, backing_gen, handle_type, handle, btime_s "
                     "FROM inodes WHERE backing_ino = ? ORDER BY id"));
    RETURN_IF_ERROR(rows->Bind(1, ino));
    std::vector<std::pair<InodeId, StoredObject>> found;
    RETURN_IF_ERROR(rows->ForEachRow([&](sqlite3::Statement &row) {
      StoredObject stored;
      stored.gen = row.Column<uint64_t>(1);
      if (!row.ColumnIsNull(3)) {
        stored.handle = Handled{.type = row.Column<int64_t>(2),
                                .bytes = row.Column<std::string>(3)};
      }
      if (!row.ColumnIsNull(4)) {
        stored.btime = row.Column<int64_t>(4);
      }
      found.emplace_back(row.Column<int64_t>(0), std::move(stored));
      return absl::OkStatus();
    }));
    return found;
  }

 private:
  absl::Status SetHandle(InodeId id, const Handled &handle) {
    ASSIGN_OR_RETURN(sqlite3::Statement * set,
                     db_.Prepared("UPDATE inodes SET handle_type = ?, handle "
                                  "= ? WHERE id = ?"));
    std::vector<uint8_t> blob(handle.bytes.begin(), handle.bytes.end());
    RETURN_IF_ERROR(set->Bind(1, handle.type));
    RETURN_IF_ERROR(set->Bind(2, std::span<const uint8_t>(blob)));
    RETURN_IF_ERROR(set->Bind(3, id));
    return set->ExecuteOnce();
  }

  absl::Status DropHandle(InodeId id) {
    ASSIGN_OR_RETURN(sqlite3::Statement * none,
                     db_.Prepared("UPDATE inodes SET handle_type = NULL, "
                                  "handle = NULL WHERE id = ?"));
    RETURN_IF_ERROR(none->Bind(1, id));
    return none->ExecuteOnce();
  }

  sqlite3::Connection db_;
  MountFds mounts_;
  absl::BitGen bitgen_ = SeededBitGen();
  Context ctx_;
};

absl::StatusOr<std::optional<InodeId>> AskRow(FreshCache &cache, uint64_t ino,
                                              const ProbedObject &probe) {
  return RowOfBackingObject(cache.ctx(), HandleOf(probe.handle), probe.gen,
                            StxWithBtime(ino, probe.btime));
}

absl::StatusOr<UpsertResult> Upsert(FreshCache &cache,
                                    const ProbedObject &probe) {
  return UpsertInode(cache.ctx(), BeginFill(cache.ctx()),
                     HandleOf(probe.handle),
                     StxWithBtime(kObjectIno, probe.btime), probe.gen,
                     StatOnDisk::kNotKnownToDiffer);
}

using Rows = std::vector<std::pair<InodeId, StoredObject>>;

// The rows of `rows` that are the probe's object.
std::vector<InodeId> MatchesOf(const Rows &rows, const ProbedObject &probe) {
  std::vector<InodeId> matches;
  for (const auto &[id, stored] : rows) {
    if (IsSameObject(stored, probe)) {
      matches.push_back(id);
    }
  }
  return matches;
}

// One row of a number: RowOfBackingObject says it is the probe's object
// exactly where the specification does, for every row and every probe; and
// no other number's probe finds it.
TEST(MatchingRowsTest, RowOfBackingObjectOfOneRowFollowsTheSpecification) {
  for (const StoredObject &stored : StoredObjects()) {
    FreshCache cache;
    ASSERT_OK_AND_ASSIGN(InodeId id, cache.Store(kObjectIno, stored));
    for (const ProbedObject &probe : ProbedObjects()) {
      std::optional<InodeId> want;
      if (IsSameObject(stored, probe)) {
        want = id;
      }
      ASSERT_THAT(AskRow(cache, kObjectIno, probe), IsOkAndHolds(want))
          << "stored gen " << stored.gen << ", probe gen " << probe.gen
          << ", probe handle " << probe.handle.type << probe.handle.bytes;
      // Another number's row is not this one's, whatever else agrees.
      ASSERT_THAT(AskRow(cache, kFarOffIno, probe),
                  IsOkAndHolds(std::optional<InodeId>()));
    }
  }
}

// What UpsertInode of `probe` left, over the one row `id` of `stored`.
void ExpectOneRowAfter(FreshCache &cache, InodeId id,
                       const StoredObject &stored, const ProbedObject &probe) {
  absl::StatusOr<UpsertResult> upserted = Upsert(cache, probe);
  ASSERT_THAT(upserted, IsOk());
  absl::StatusOr<Rows> rows = cache.Rows(kObjectIno);
  ASSERT_THAT(rows, IsOk());
  ASSERT_EQ(rows->size(), 1u);
  EXPECT_EQ(rows->front().first, upserted->id);
  if (IsSameObject(stored, probe)) {
    EXPECT_FALSE(upserted->created);
    EXPECT_EQ(upserted->id, id);
    return;
  }
  EXPECT_TRUE(upserted->created);
  EXPECT_NE(upserted->id, id);
  EXPECT_EQ(rows->front().second.gen, probe.gen);
  EXPECT_THAT(rows->front().second.handle, Optional(Eq(probe.handle)));
  EXPECT_EQ(rows->front().second.btime, probe.btime);
}

// One row of a number, then UpsertInode of a probe: the row stays (updated, its
// id and nodeid) if it is the same object, else it goes and a new row is the
// only one of the number.
TEST(MatchingRowsTest, UpsertInodeOfOneRowKeepsOrReplacesAsSpecified) {
  for (const StoredObject &stored : StoredObjects()) {
    for (const ProbedObject &probe : ProbedObjects()) {
      FreshCache cache;
      ASSERT_OK_AND_ASSIGN(InodeId id, cache.Store(kObjectIno, stored));
      ExpectOneRowAfter(cache, id, stored, probe);
    }
  }
}

// Two rows of one number, made by hand (UpsertInode never makes a second), of
// different generations.
struct TwoRows {
  absl_nonnull std::unique_ptr<FreshCache> cache =
      std::make_unique<FreshCache>();
  InodeId first = 0;
  InodeId second = 0;
};

absl::StatusOr<TwoRows> MakeTwoRows(const StoredObject &first,
                                    const StoredObject &second) {
  TwoRows two;
  ASSIGN_OR_RETURN(two.first, two.cache->Store(kObjectIno, first));
  ASSIGN_OR_RETURN(two.second, two.cache->Store(kFarOffIno, second));
  RETURN_IF_ERROR(two.cache->Renumber(two.second, kObjectIno, second.gen));
  return two;
}

// The pairs of rows two rows of one number can be (their generations differ).
std::vector<std::pair<StoredObject, StoredObject>> PairsOfRows() {
  std::vector<StoredObject> all = StoredObjects();
  std::vector<std::pair<StoredObject, StoredObject>> pairs;
  for (const StoredObject &first : all) {
    for (const StoredObject &second : all) {
      if (first.gen != second.gen) {
        pairs.emplace_back(first, second);
      }
    }
  }
  return pairs;
}

// Two rows of one number which no probe matches both of: RowOfBackingObject
// says the one that matches, or none. A probe that matches both is left out:
// it asks of a cache that UpsertInode calls alone cannot make (a
// ReinstateInode can: ReinstateBesideAStaleRowLeavesTwoRowsNoProbeMatchesBoth).
TEST(MatchingRowsTest, RowOfBackingObjectOfTwoRowsFollowsTheSpecification) {
  int64_t asked = 0;
  for (const auto &[first, second] : PairsOfRows()) {
    ASSERT_OK_AND_ASSIGN(TwoRows two, MakeTwoRows(first, second));
    ASSERT_OK_AND_ASSIGN(Rows rows, two.cache->Rows(kObjectIno));
    ASSERT_EQ(rows.size(), 2u);
    for (const ProbedObject &probe : ProbedObjects()) {
      std::vector<InodeId> matches = MatchesOf(rows, probe);
      if (matches.size() > 1) {
        continue;
      }
      ++asked;
      std::optional<InodeId> want;
      if (!matches.empty()) {
        want = matches.front();
      }
      ASSERT_THAT(AskRow(*two.cache, kObjectIno, probe), IsOkAndHolds(want));
    }
  }
  EXPECT_GT(asked, 0);
}

// UpsertInode of a probe over two rows, one of which may match it.
void ExpectUpsertOverTwoRows(const StoredObject &first,
                             const StoredObject &second,
                             const ProbedObject &probe) {
  absl::StatusOr<TwoRows> two = MakeTwoRows(first, second);
  ASSERT_THAT(two, IsOk());
  absl::StatusOr<Rows> before = two->cache->Rows(kObjectIno);
  ASSERT_THAT(before, IsOk());
  std::vector<InodeId> matches = MatchesOf(*before, probe);
  if (matches.size() > 1) {
    return;
  }
  absl::StatusOr<UpsertResult> upserted = Upsert(*two->cache, probe);
  ASSERT_THAT(upserted, IsOk());
  absl::StatusOr<Rows> after = two->cache->Rows(kObjectIno);
  ASSERT_THAT(after, IsOk());
  if (matches.empty()) {
    // None is the object: both rows are stale, and go.
    EXPECT_TRUE(upserted->created);
    EXPECT_NE(upserted->id, two->first);
    EXPECT_NE(upserted->id, two->second);
    ASSERT_EQ(after->size(), 1u);
    EXPECT_EQ(after->front().first, upserted->id);
    return;
  }
  // One is: it is updated. The other is left (UpsertInode's header: only when
  // no row matches are they all invalidated). UpsertInode alone never makes a
  // number with the two; a ReinstateInode can, and then this is what comes.
  EXPECT_FALSE(upserted->created);
  EXPECT_EQ(upserted->id, matches.front());
  EXPECT_EQ(after->size(), 2u);
}

// The same two rows, UpsertInode of a probe: the one that matches is updated
// (the other, stale, stays: it is invalidated only when none matches); with
// none matching both go and a new row is the only one.
TEST(MatchingRowsTest, UpsertInodeOfTwoRowsUpdatesTheMatchOrReplacesBoth) {
  for (const auto &[first, second] : PairsOfRows()) {
    for (const ProbedObject &probe : ProbedObjects()) {
      ExpectUpsertOverTwoRows(first, second, probe);
    }
  }
}

// What should hold, and the search for a way in that is not by hand: through
// UpsertInode calls alone, from an empty cache, a number never has two rows
// that a probe can match both of, since a row is inserted only after the
// stale ones are deleted. Every sequence of up to three UpsertInode calls
// over all the probes, and of four over a few, is checked after each call: one
// row of the number, the one the call returned; no probe matches two rows; and
// RowOfBackingObject finds that row for the probe just upserted. (A row is
// inserted in one more place, ReinstateInode, which looks for no other row of
// the number: the tests after this one.)
class SequenceCheck {
 public:
  explicit SequenceCheck(std::vector<ProbedObject> probes)
      : probes_(std::move(probes)) {}

  // Every sequence of `depth` probes; the failure of the first, as text.
  std::string Run(size_t depth) {
    std::vector<size_t> pick(depth, 0);
    do {
      std::string failure = CheckOne(pick);
      if (!failure.empty()) {
        return failure;
      }
    } while (Next(pick));
    return "";
  }

 private:
  bool Next(std::vector<size_t> &pick) const {
    for (size_t k = pick.size(); k-- > 0;) {
      if (++pick[k] < probes_.size()) {
        return true;
      }
      pick[k] = 0;
    }
    return false;
  }

  // What is wrong after the upsert of `probe` that returned `id`, or "".
  std::string_view WrongAfter(FreshCache &cache, const ProbedObject &probe,
                              InodeId id) const {
    absl::StatusOr<Rows> rows = cache.Rows(kObjectIno);
    if (!rows.ok() || rows->size() != 1 || rows->front().first != id) {
      return "not one row, the returned one";
    }
    for (const ProbedObject &other : probes_) {
      if (MatchesOf(*rows, other).size() > 1) {
        return "a probe matches two rows";
      }
    }
    absl::StatusOr<std::optional<InodeId>> found =
        AskRow(cache, kObjectIno, probe);
    if (!found.ok() || !found->has_value() || **found != id) {
      return "RowOfBackingObject does not find the upserted row";
    }
    return "";
  }

  std::string CheckOne(const std::vector<size_t> &pick) {
    FreshCache cache;
    std::string steps;
    for (size_t index : pick) {
      const ProbedObject &probe = probes_[index];
      absl::StrAppend(
          &steps, " [gen ", probe.gen, " handle ", probe.handle.type,
          probe.handle.bytes, " btime ",
          probe.btime.has_value() ? absl::StrCat(*probe.btime) : "-", "]");
      absl::StatusOr<UpsertResult> upserted = Upsert(cache, probe);
      if (!upserted.ok()) {
        return absl::StrCat("UpsertInode failed after", steps, ": ",
                            upserted.status().ToString());
      }
      std::string_view wrong = WrongAfter(cache, probe, upserted->id);
      if (!wrong.empty()) {
        return absl::StrCat(wrong, " after", steps);
      }
    }
    return "";
  }

  std::vector<ProbedObject> probes_;
};

TEST(MatchingRowsTest, NoSequenceOfUpsertsLeavesTwoRowsThatAProbeMatchesBoth) {
  EXPECT_EQ(SequenceCheck(ProbedObjects()).Run(3), "");
  std::vector<ProbedObject> few;
  for (const ProbedObject &probe : ProbedObjects()) {
    bool simple = probe.gen < 2 && probe.handle.type == 1 &&
                  probe.btime != std::optional<int64_t>(kLater);
    if (simple) {
      few.push_back(probe);
    }
  }
  EXPECT_EQ(SequenceCheck(few).Run(4), "");
}

// ReinstateInode gives a removed record's nodeid its row back, for a
// relinked O_TMPFILE file, and looks for no other row of the number: a stale
// row, of an object that was there before, can stay beside it. A sequence
// of steps, each an UpsertInode or a ReinstateInode of one of the objects a
// file system names, from an empty cache, is checked after each step: how many
// rows the number has, and whether a probe of one of the objects matches two.
struct Step {
  bool reinstate = false;
  size_t object = 0;
};

// What the sequences over `objects` came to.
struct SequencesCame {
  size_t most_rows = 0;
  int64_t refused = 0;  // ReinstateInode calls the database refused
  std::string two_matches;
};

constexpr InodeId kFirstReinstatedId = 1000;

// An UpsertInode of `object` answers the row that matched it before, not
// created; with none, a new row, created; and RowOfBackingObject then finds
// the row it answered.
void ExpectUpsertAnswers(FreshCache &cache, const ProbedObject &object) {
  absl::StatusOr<Rows> before = cache.Rows(kObjectIno);
  ASSERT_THAT(before, IsOk());
  std::vector<InodeId> matches = MatchesOf(*before, object);
  absl::StatusOr<UpsertResult> upserted = Upsert(cache, object);
  ASSERT_THAT(upserted, IsOk());
  EXPECT_EQ(upserted->created, matches.empty());
  if (!matches.empty()) {
    EXPECT_THAT(matches, Contains(upserted->id));
  }
  EXPECT_THAT(AskRow(cache, kObjectIno, object),
              IsOkAndHolds(std::optional<InodeId>(upserted->id)));
}
constexpr uint32_t kReinstatedFuseGen = 5;

// Runs the sequence `steps` of the objects, adding what comes up to `came`.
void RunSteps(const std::vector<ProbedObject> &objects,
              const std::vector<Step> &steps, SequencesCame &came) {
  FreshCache cache;
  InodeId next_id = kFirstReinstatedId;
  std::string done;
  for (const Step &step : steps) {
    const ProbedObject &object = objects[step.object];
    absl::StrAppend(&done, step.reinstate ? " reinstate " : " upsert ",
                    step.object);
    if (step.reinstate) {
      InodeId id = next_id++;
      absl::Status status =
          ReinstateInode(cache.ctx(), AnswerMark(cache.ctx().answers, id), id,
                         kReinstatedFuseGen, HandleOf(object.handle),
                         StxWithBtime(kObjectIno, object.btime), object.gen,
                         ReinstatedHold::kNone);
      came.refused += status.ok() ? 0 : 1;
    } else {
      ASSERT_NO_FATAL_FAILURE(ExpectUpsertAnswers(cache, object));
    }
    absl::StatusOr<Rows> rows = cache.Rows(kObjectIno);
    ASSERT_THAT(rows, IsOk());
    came.most_rows = std::max(came.most_rows, rows->size());
    for (const ProbedObject &probe : objects) {
      if (MatchesOf(*rows, probe).size() > 1 && came.two_matches.empty()) {
        came.two_matches = done;
      }
    }
  }
}

SequencesCame RunAllSequences(const std::vector<ProbedObject> &objects,
                              size_t depth) {
  SequencesCame came;
  std::vector<Step> kinds;
  kinds.reserve(2 * objects.size());
  for (size_t object = 0; object < objects.size(); ++object) {
    kinds.push_back({.reinstate = false, .object = object});
    kinds.push_back({.reinstate = true, .object = object});
  }
  std::vector<size_t> pick(depth, 0);
  bool more = true;
  while (more) {
    std::vector<Step> steps;
    steps.reserve(pick.size());
    for (size_t index : pick) {
      steps.push_back(kinds[index]);
    }
    RunSteps(objects, steps, came);
    more = false;
    for (size_t k = pick.size(); k-- > 0 && !more;) {
      if (++pick[k] < kinds.size()) {
        more = true;
      } else {
        pick[k] = 0;
      }
    }
  }
  return came;
}

// ext4, xfs and btrfs: two objects of one inode number differ in the
// generation, the handle (which encodes it) and the birth time.
TEST(MatchingRowsTest,
     ReinstateBesideAStaleRowLeavesTwoRowsNoProbeMatchesBoth) {
  std::vector<ProbedObject> objects = {
      ProbedObject{.gen = 1,
                   .handle = Handled{.type = 1, .bytes = "a"},
                   .btime = kEarlier},
      ProbedObject{.gen = 2,
                   .handle = Handled{.type = 1, .bytes = "b"},
                   .btime = kLater}};
  SequencesCame came = RunAllSequences(objects, kMostSteps);
  // The stale row of the other object does come up beside the reinstated one:
  EXPECT_EQ(came.most_rows, kTwoRows);
  // and no probe of either object matches both.
  EXPECT_EQ(came.two_matches, "");
}

// A file system that shows neither a generation nor a birth time and gives
// the same handle again: its objects of one number are one identity, and the
// generation 0 of both makes the second row a constraint error, so there is
// never a second row. This is not "all is well": after the refusal an
// UpsertInode of the object answers the standing row's id, not the one the
// ReinstateInode was asked to give back, so the object has two nodeids until
// the kernel's last FORGET of the first, and a store through the old one is
// not seen in the standing row's attributes. It takes a file system with no
// generation, no birth time and the same handle for a new object; by reading,
// none that dcfs supports is one.
TEST(MatchingRowsTest, ReinstateOfTheSameIdentityIsRefusedNotAStaleRow) {
  std::vector<ProbedObject> objects = {
      ProbedObject{.gen = 0,
                   .handle = Handled{.type = 1, .bytes = "h"},
                   .btime = std::nullopt}};
  SequencesCame came = RunAllSequences(objects, kMostSteps);
  EXPECT_EQ(came.most_rows, kOneRow);
  EXPECT_GT(came.refused, 0);
  EXPECT_EQ(came.two_matches, "");
}

}  // namespace
}  // namespace dcfs
