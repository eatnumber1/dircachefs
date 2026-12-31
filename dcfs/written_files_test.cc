// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/written_files.h"

#include <fcntl.h>
#include <linux/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/types/optional_ref.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/fd.h"
#include "dcfs/change_clock.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

constexpr int64_t kFirst = 1;
constexpr int64_t kSecond = 2;
constexpr int64_t kThird = 3;
constexpr int64_t kNone = 99;  // An inode with no entry.
constexpr size_t kCap = 2;
constexpr size_t kAll = 3;  // The cap of the tests that hold every entry.
constexpr mode_t kFileMode = 0600;
constexpr size_t kDirentBytes = 4096;

// An open file of its own, which WrittenFiles never uses, and its inode.
struct Placeholder {
  FileDescriptor fd;
  ino_t ino = 0;
};

Placeholder OpenPlaceholder() {
  absl::StatusOr<FileDescriptor> opened = BackingOpenat(
      DirFd::kCwd, "/tmp", O_TMPFILE | O_RDWR | O_CLOEXEC, kFileMode);
  CHECK_OK(opened);
  absl::StatusOr<struct stat> st = BackingFstat(*opened);
  CHECK_OK(st);
  return Placeholder{.fd = *std::move(opened), .ino = st->st_ino};
}

ino_t InodeOf(const FileDescriptor &fd) {
  absl::StatusOr<struct stat> st = BackingFstat(fd);
  CHECK_OK(st);
  return st->st_ino;
}

// How many descriptors this process has open (/proc/self/fd's entries, the
// one it reads them through included).
size_t OpenDescriptors() {
  absl::StatusOr<FileDescriptor> dir = BackingOpenat(
      DirFd::kCwd, "/proc/self/fd", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  CHECK_OK(dir);
  std::vector<std::string> names;
  char buffer[kDirentBytes];
  while (true) {
    absl::StatusOr<ssize_t> read =
        BackingGetdents64(*dir, buffer, sizeof buffer);
    CHECK_OK(read);
    if (*read == 0) break;
    CHECK_OK(ForEachDirentName(
        std::span(buffer).first(static_cast<size_t>(*read)),
        [&](std::string_view name) { names.emplace_back(name); }));
  }
  return names.size();
}

// The marks of the changes, which no answer looks at here.
ChangeClock &Answers() {
  static absl::NoDestructor<ChangeClock> clock;
  return *clock;
}
AnswerMark MarkOf(int64_t id) { return {Answers(), id}; }
AnswerMark MarkOfAll(const WrittenFiles &files) {
  std::vector<int64_t> ids;
  files.ForEach([&](int64_t id, bool /*holds*/) { ids.push_back(id); });
  return {Answers(), ids};
}

// Hold of a fresh descriptor: the status, the inode of the file, and
// whether the descriptor stayed open (the process holds one more).
struct HoldResult {
  absl::Status status;
  ino_t ino = 0;
  bool stayed_open = false;
};

HoldResult HoldNew(WrittenFiles &files, int64_t id) {
  Placeholder placeholder = OpenPlaceholder();
  size_t before = OpenDescriptors();
  absl::Status held = files.Hold(MarkOf(id), id, std::move(placeholder.fd));
  // `before` counted the placeholder, which Hold took over.
  return HoldResult{.status = held,
                    .ino = placeholder.ino,
                    .stayed_open = OpenDescriptors() == before};
}

TEST(WrittenFilesTest, AnEntryStartsWithoutADescriptor) {
  WrittenFiles files(kCap);
  files.Add(MarkOf(kFirst), kFirst);
  EXPECT_TRUE(files.Contains(kFirst));
  EXPECT_FALSE(files.Holds(kFirst));
  EXPECT_EQ(files.entries(), 1);
  EXPECT_EQ(files.held(), 0);
  EXPECT_FALSE(files.Contains(kNone));
  EXPECT_FALSE(files.Holds(kNone));
}

TEST(WrittenFilesTest, HoldGivesAnEntryItsDescriptorAndTakeReturnsThatOne) {
  WrittenFiles files(kCap);
  files.Add(MarkOf(kFirst), kFirst);
  HoldResult held = HoldNew(files, kFirst);
  ASSERT_THAT(held.status, IsOk());
  EXPECT_TRUE(held.stayed_open);
  EXPECT_TRUE(files.Holds(kFirst));
  EXPECT_EQ(files.held(), 1);
  std::optional<FileDescriptor> taken = files.Take(MarkOf(kFirst), kFirst);
  if (!taken.has_value()) FAIL() << "Take returned no descriptor";
  EXPECT_EQ(InodeOf(*taken), held.ino);
  EXPECT_FALSE(files.Contains(kFirst));
  EXPECT_EQ(files.entries(), 0);
  EXPECT_EQ(files.held(), 0);
}

TEST(WrittenFilesTest, TakeOfAnEntryWithoutADescriptorReturnsNone) {
  WrittenFiles files(kCap);
  files.Add(MarkOf(kFirst), kFirst);
  EXPECT_FALSE(files.Take(MarkOf(kFirst), kFirst).has_value());
  EXPECT_FALSE(files.Contains(kFirst));
  EXPECT_FALSE(files.Take(MarkOf(kFirst), kFirst)
                   .has_value());  // Nor does a missing one.
}

TEST(WrittenFilesTest, AddKeepsAnEntryThatHoldsADescriptor) {
  WrittenFiles files(kCap);
  files.Add(MarkOf(kFirst), kFirst);
  ASSERT_THAT(HoldNew(files, kFirst).status, IsOk());
  files.Add(MarkOf(kFirst), kFirst);
  EXPECT_TRUE(files.Holds(kFirst));
  EXPECT_EQ(files.held(), 1);
}

TEST(WrittenFilesTest, AFileThatLosesANameHoldsNoneUntilItsTake) {
  WrittenFiles files(kCap);
  files.Add(MarkOf(kFirst), kFirst);
  ASSERT_THAT(HoldNew(files, kFirst).status, IsOk());
  size_t open_before = OpenDescriptors();
  files.LoseName(kFirst);
  EXPECT_EQ(OpenDescriptors(), open_before - 1);
  EXPECT_TRUE(files.Contains(kFirst));
  EXPECT_FALSE(files.Holds(kFirst));
  EXPECT_EQ(files.held(), 0);
  // One without an entry gets none by that, and holds none once it has one.
  files.LoseName(kSecond);
  EXPECT_FALSE(files.Contains(kSecond));
  for (int64_t id : {kFirst, kSecond}) {
    files.Add(MarkOf(id), id);
    EXPECT_TRUE(files.LostAName(id));
    EXPECT_THAT(HoldNew(files, id).status,
                StatusIs(absl::StatusCode::kFailedPrecondition,
                         HasSubstr("has lost a name")));
    EXPECT_FALSE(files.Take(MarkOf(id), id).has_value());
    EXPECT_FALSE(files.LostAName(id));
    files.Add(MarkOf(id), id);
    EXPECT_THAT(HoldNew(files, id).status, IsOk());
  }
  files.LoseName(kThird);
  files.Clear(MarkOfAll(files));
  EXPECT_FALSE(files.LostAName(kThird));
}

TEST(WrittenFilesTest, HeldOfGivesTheHeldDescriptor) {
  WrittenFiles files(kCap);
  files.Add(MarkOf(kFirst), kFirst);
  files.Add(MarkOf(kSecond), kSecond);
  HoldResult held = HoldNew(files, kFirst);
  ASSERT_THAT(held.status, IsOk());
  absl::optional_ref<const FileDescriptor> fd = files.HeldOf(kFirst);
  if (!fd.has_value()) FAIL() << "HeldOf returned no descriptor";
  EXPECT_EQ(InodeOf(*fd), held.ino);
  EXPECT_FALSE(files.HeldOf(kSecond).has_value()) << "an entry holding none";
  EXPECT_FALSE(files.HeldOf(kNone).has_value()) << "no entry";
}

// What the last release read is noted until the next Add (a writable open
// beginning), kept by Hold, and gone with the entry; none is noted for an
// inode with no entry. Each field counts, the mode for the set-id bits.
TEST(WrittenFilesTest, ReleasedFieldsLastUntilTheNextAdd) {
  WrittenFiles files(kCap);
  files.Add(MarkOf(kFirst), kFirst);
  EXPECT_EQ(files.ReleasedOf(kFirst), std::nullopt);
  // chosen: fields that differ from each other and from zero.
  constexpr uint16_t kSetuidMode = 04755;
  constexpr uint16_t kPlainMode = 0755;
  constexpr uint64_t kSize = 4;
  constexpr uint64_t kBlocks = 8;
  constexpr struct statx_timestamp kMtime = {
      .tv_sec = 1, .tv_nsec = 2, .__reserved = 0};
  constexpr struct statx_timestamp kCtime = {
      .tv_sec = 3, .tv_nsec = 4, .__reserved = 0};
  WrittenFiles::StoreFields fields = {.mode = kSetuidMode,
                                      .size = kSize,
                                      .blocks = kBlocks,
                                      .mtime = kMtime,
                                      .ctime = kCtime};
  files.NoteReleased(kFirst, fields);
  ASSERT_THAT(HoldNew(files, kFirst).status, IsOk());
  EXPECT_EQ(files.ReleasedOf(kFirst), fields);
  // Each field that differs alone makes them differ.
  auto differs = [&](auto &&change) {
    WrittenFiles::StoreFields changed = fields;
    change(changed);
    return files.ReleasedOf(kFirst) != changed;
  };
  using Fields = WrittenFiles::StoreFields;
  EXPECT_TRUE(differs([](Fields &f) { f.mode = kPlainMode; }));
  EXPECT_TRUE(differs([](Fields &f) { ++f.size; }));
  EXPECT_TRUE(differs([](Fields &f) { ++f.blocks; }));
  EXPECT_TRUE(differs([](Fields &f) { ++f.atime.tv_sec; }));
  EXPECT_TRUE(differs([](Fields &f) { ++f.atime.tv_nsec; }));
  EXPECT_TRUE(differs([](Fields &f) { ++f.mtime.tv_sec; }));
  EXPECT_TRUE(differs([](Fields &f) { ++f.mtime.tv_nsec; }));
  EXPECT_TRUE(differs([](Fields &f) { ++f.ctime.tv_sec; }));
  EXPECT_TRUE(differs([](Fields &f) { ++f.ctime.tv_nsec; }));
  WrittenFiles::StoreFields later = fields;
  ++later.ctime.tv_nsec;
  files.Add(MarkOf(kFirst), kFirst);
  EXPECT_EQ(files.ReleasedOf(kFirst), std::nullopt);
  EXPECT_TRUE(files.Holds(kFirst));
  files.NoteReleased(kFirst, later);
  files.Take(MarkOf(kFirst), kFirst);
  EXPECT_EQ(files.ReleasedOf(kFirst), std::nullopt);
  files.NoteReleased(kNone, fields);
  EXPECT_EQ(files.ReleasedOf(kNone), std::nullopt);
  EXPECT_FALSE(files.Contains(kNone));
}

TEST(WrittenFilesTest, HoldOfAnInodeWithNoEntryIsRefusedAndClosed) {
  WrittenFiles files(kCap);
  HoldResult held = HoldNew(files, kFirst);
  EXPECT_THAT(held.status, StatusIs(absl::StatusCode::kFailedPrecondition,
                                    HasSubstr("has no entry")));
  EXPECT_FALSE(held.stayed_open);
  EXPECT_EQ(files.held(), 0);
  EXPECT_EQ(files.entries(), 0);
}

TEST(WrittenFilesTest, HoldOfAnEntryThatHoldsOneIsRefusedAndClosed) {
  WrittenFiles files(kCap);
  files.Add(MarkOf(kFirst), kFirst);
  HoldResult first = HoldNew(files, kFirst);
  ASSERT_THAT(first.status, IsOk());
  HoldResult again = HoldNew(files, kFirst);
  EXPECT_THAT(again.status, StatusIs(absl::StatusCode::kFailedPrecondition,
                                     HasSubstr("holds a descriptor")));
  EXPECT_FALSE(again.stayed_open);
  std::optional<FileDescriptor> taken = files.Take(MarkOf(kFirst), kFirst);
  if (!taken.has_value()) FAIL() << "Take returned no descriptor";
  EXPECT_EQ(InodeOf(*taken), first.ino);  // Still the first's.
}

TEST(WrittenFilesTest, HoldAtTheCapIsRefusedAndClosedUntilOneIsTaken) {
  WrittenFiles files(1);
  files.Add(MarkOf(kFirst), kFirst);
  files.Add(MarkOf(kSecond), kSecond);
  ASSERT_THAT(HoldNew(files, kFirst).status, IsOk());
  EXPECT_FALSE(files.HasRoom());
  HoldResult refused = HoldNew(files, kSecond);
  EXPECT_THAT(refused.status, StatusIs(absl::StatusCode::kFailedPrecondition,
                                       HasSubstr("the cap")));
  EXPECT_FALSE(refused.stayed_open);
  EXPECT_FALSE(files.Holds(kSecond));
  EXPECT_EQ(files.held(), 1);
  EXPECT_TRUE(files.Take(MarkOf(kFirst), kFirst).has_value());
  EXPECT_TRUE(files.HasRoom());
  EXPECT_THAT(HoldNew(files, kSecond).status, IsOk());
  EXPECT_TRUE(files.Holds(kSecond));
}

TEST(WrittenFilesTest, ACapOfNoneHoldsNone) {
  WrittenFiles files(0);
  files.Add(MarkOf(kFirst), kFirst);
  EXPECT_FALSE(files.HasRoom());
  EXPECT_THAT(HoldNew(files, kFirst).status,
              StatusIs(absl::StatusCode::kFailedPrecondition));
  EXPECT_FALSE(files.Holds(kFirst));
  EXPECT_EQ(files.held(), 0);
}

TEST(WrittenFilesTest, ClearRemovesEveryEntryAndTheCount) {
  WrittenFiles files(kAll);
  for (int64_t id : {kFirst, kSecond, kThird}) {
    files.Add(MarkOf(id), id);
    ASSERT_THAT(HoldNew(files, id).status, IsOk());
  }
  files.Add(MarkOf(kNone), kNone);
  ASSERT_EQ(files.held(), kAll);
  size_t open_before = OpenDescriptors();
  files.Clear(MarkOfAll(files));
  EXPECT_EQ(files.entries(), 0);
  EXPECT_EQ(files.held(), 0);
  EXPECT_TRUE(files.HasRoom());
  EXPECT_EQ(OpenDescriptors(), open_before - kAll);  // They are closed.
}

TEST(WrittenFilesTest, ForEachVisitsEveryEntryWithWhetherItHolds) {
  WrittenFiles files(kAll);
  files.Add(MarkOf(kFirst), kFirst);
  files.Add(MarkOf(kSecond), kSecond);
  ASSERT_THAT(HoldNew(files, kSecond).status, IsOk());
  std::vector<std::pair<int64_t, bool>> seen;
  files.ForEach([&](int64_t id, bool holds) { seen.emplace_back(id, holds); });
  EXPECT_THAT(seen,
              ::testing::UnorderedElementsAre(::testing::Pair(kFirst, false),
                                              ::testing::Pair(kSecond, true)));
}

// What a plain map of entries says, to count again.
struct Model {
  // Entry -> the inode of the file whose descriptor it holds, if it holds one.
  absl::flat_hash_map<int64_t, std::optional<ino_t>> entries;
  absl::flat_hash_set<int64_t> lost_a_name;

  size_t Holding() const {
    size_t holding = 0;
    for (const auto &[id, ino] : entries) holding += ino.has_value() ? 1 : 0;
    return holding;
  }
};

// Holds a fresh descriptor in `id`'s entry, and in the model if the cap and
// the entry allow it: the status and whether the descriptor stays open say
// the same.
void ApplyHold(int64_t id, size_t cap, WrittenFiles &files, Model &model) {
  HoldResult held = HoldNew(files, id);
  auto entry = model.entries.find(id);
  bool allowed = entry != model.entries.end() && !entry->second.has_value() &&
                 !model.lost_a_name.contains(id) && model.Holding() < cap;
  EXPECT_EQ(held.status.ok(), allowed);
  EXPECT_EQ(held.stayed_open, allowed);
  if (allowed) entry->second = held.ino;
}

// Takes `id`'s entry from `files` and the model: the descriptor that comes
// back is the one that entry was given.
void ApplyTake(int64_t id, WrittenFiles &files, Model &model) {
  std::optional<FileDescriptor> taken = files.Take(MarkOf(id), id);
  model.lost_a_name.erase(id);
  auto entry = model.entries.find(id);
  // An entry with no inode is one that holds no descriptor: nothing to take.
  std::optional<ino_t> expected;
  if (entry != model.entries.end()) expected = entry->second;
  ASSERT_EQ(taken.has_value(), expected.has_value());
  if (taken.has_value()) EXPECT_EQ(InodeOf(taken.value()), expected);
  if (entry != model.entries.end()) model.entries.erase(entry);
}

enum class Operation : uint8_t { kAdd, kHold, kTake, kLoseName, kClear };
constexpr int kOperations = static_cast<int>(Operation::kClear) + 1;

// One operation on `files` and on the model.
void Apply(Operation operation, int64_t id, size_t cap, WrittenFiles &files,
           Model &model) {
  switch (operation) {
    case Operation::kAdd:
      files.Add(MarkOf(id), id);
      model.entries.try_emplace(id);
      return;
    case Operation::kHold:
      ApplyHold(id, cap, files, model);
      return;
    case Operation::kTake:
      ApplyTake(id, files, model);
      return;
    case Operation::kLoseName:
      files.LoseName(id);
      model.lost_a_name.insert(id);
      if (auto entry = model.entries.find(id); entry != model.entries.end()) {
        entry->second.reset();
      }
      return;
    case Operation::kClear:
      files.Clear(MarkOfAll(files));
      model.entries.clear();
      model.lost_a_name.clear();
      return;
  }
}

// A generator of its own, so that the sequence is the same on every run: a
// failing step can be replayed. (splitmix64, Steele, Lea and Flood.)
class Sequence {
 public:
  explicit Sequence(uint64_t seed) : state_(seed) {}

  // A number in [0, bound).
  int Below(int bound) {
    state_ += kIncrement;
    uint64_t z = state_;
    z = (z ^ (z >> kShiftA)) * kMultiplyA;
    z = (z ^ (z >> kShiftB)) * kMultiplyB;
    z ^= z >> kShiftC;
    return static_cast<int>(z % static_cast<uint64_t>(bound));
  }

 private:
  static constexpr uint64_t kIncrement = 0x9e3779b97f4a7c15;
  static constexpr uint64_t kMultiplyA = 0xbf58476d1ce4e5b9;
  static constexpr uint64_t kMultiplyB = 0x94d049bb133111eb;
  static constexpr int kShiftA = 30;
  static constexpr int kShiftB = 27;
  static constexpr int kShiftC = 31;

  uint64_t state_;
};

// The count is the number of entries that hold a descriptor, after every
// step of any sequence of the operations, and each entry holds the
// descriptor it was given: against a plain map.
TEST(WrittenFilesTest, TheCountEqualsTheEntriesHoldingAfterEveryOperation) {
  constexpr size_t kMaxHeld = 5;
  constexpr int kIds = 12;
  constexpr int kSteps = 20000;
  constexpr int kClearOneIn = 40;
  constexpr uint64_t kSeed = 20261213;
  Sequence random(kSeed);
  WrittenFiles files(kMaxHeld);
  Model model;
  for (int step = 0; step < kSteps; ++step) {
    int64_t id = random.Below(kIds);
    auto operation = static_cast<Operation>(random.Below(kOperations));
    // Clear is rare, so that the entries pile up between.
    if (operation == Operation::kClear && random.Below(kClearOneIn) != 0) {
      operation = Operation::kAdd;
    }
    Apply(operation, id, kMaxHeld, files, model);
    ASSERT_EQ(files.held(), model.Holding()) << "step " << step;
    ASSERT_EQ(files.entries(), model.entries.size()) << "step " << step;
    ASSERT_LE(files.held(), kMaxHeld) << "step " << step;
    for (int64_t entry = 0; entry < kIds; ++entry) {
      auto expected = model.entries.find(entry);
      ASSERT_EQ(files.Contains(entry), expected != model.entries.end());
      ASSERT_EQ(files.LostAName(entry), model.lost_a_name.contains(entry));
      ASSERT_EQ(files.Holds(entry), expected != model.entries.end() &&
                                        expected->second.has_value());
    }
  }
}

}  // namespace
}  // namespace dcfs
