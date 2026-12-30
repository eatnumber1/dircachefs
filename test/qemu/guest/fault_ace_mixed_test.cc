// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Sequences of a change and three events: crashes of dcfs, power cuts that
// leave the cache ahead of the backing filesystem or behind it, a full cache,
// and the requests that read what dcfs has recorded meanwhile. After every
// restart each file handle taken before it opens to the same object or is
// stale, and dcfs serves what the backing filesystem has.
#include <fcntl.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/crash_sequence_test.h"
#include "test/qemu/guest/fault_disk.h"
#include "test/qemu/guest/faulty_disks_test.h"
#include "test/qemu/guest/fill_filesystem.h"
#include "test/qemu/guest/frozen_request.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/held_handles.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::ContainerEq;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

enum class Event {
  // dcfs is killed, and starts again.
  kCrash,
  // The same, once the backing filesystem has a create that the cache lacks.
  kCrashInPhase3,
  // A create makes durable what the cache has recorded, as its phase 1 is a
  // durable commit. Then the power cut, with the backing filesystem behind.
  kCutWithTheCacheAhead,
  // A syncfs(2) of the backing filesystem, then the power cut.
  kCutWithTheCacheBehind,
  // A create that the backing filesystem has, while the cache has no space to
  // record it.
  kFullCache,
  // A lookup of every name of the sequences, after a drop of the kernel's
  // caches.
  kLookup,
  // The same with listings.
  kListing,
  kSyncPoint,
  kTakeHandles,
  // The backing filesystem loses what it writes from now until the cut. So the
  // cache gets ahead on xfs too, which commits its log when it likes.
  kLoseBackingWrites,
};

constexpr std::array kEvents = {
    Event::kCrash,
    Event::kCrashInPhase3,
    Event::kCutWithTheCacheAhead,
    Event::kCutWithTheCacheBehind,
    Event::kFullCache,
    Event::kLookup,
    Event::kListing,
    Event::kSyncPoint,
    Event::kTakeHandles,
    Event::kLoseBackingWrites,
};

std::string_view NameOf(Event event) {
  switch (event) {
    case Event::kCrash:
      return "crash";
    case Event::kCrashInPhase3:
      return "crash in phase 3";
    case Event::kCutWithTheCacheAhead:
      return "cut with the cache ahead";
    case Event::kCutWithTheCacheBehind:
      return "cut with the cache behind";
    case Event::kFullCache:
      return "full cache";
    case Event::kLookup:
      return "lookup";
    case Event::kListing:
      return "listing";
    case Event::kSyncPoint:
      return "sync point";
    case Event::kTakeHandles:
      return "take handles";
    case Event::kLoseBackingWrites:
      return "lose backing writes";
  }
  LOG(FATAL) << "no such event";
}

constexpr size_t kEventsInASequence = 3;

struct Sequence {
  Operation operation;
  std::array<Event, kEventsInASequence> events;
};

std::string NameOf(const Sequence &sequence) {
  std::string name(NameOf(sequence.operation));
  for (Event event : sequence.events) {
    absl::StrAppend(&name, ", ", NameOf(event));
  }
  return name;
}

// The first two are of a fault that dcfs had: a create that never completed its
// phase 3, a lookup that recorded a row of it, and a cut that lost the create
// and not the row. The others were drawn once.
constexpr Sequence kListed[] = {
    {.operation = Operation::kCreate,
     .events = {Event::kLoseBackingWrites, Event::kCrashInPhase3,
                Event::kLookup}},
    {.operation = Operation::kCreate,
     .events = {Event::kLoseBackingWrites, Event::kFullCache, Event::kLookup}},
    {.operation = Operation::kReplace,
     .events = {Event::kListing, Event::kCrashInPhase3, Event::kListing}},
    {.operation = Operation::kCreate,
     .events = {Event::kTakeHandles, Event::kLookup, Event::kCrash}},
    {.operation = Operation::kUnlink,
     .events = {Event::kCrashInPhase3, Event::kCutWithTheCacheAhead,
                Event::kCrashInPhase3}},
    {.operation = Operation::kUnlink,
     .events = {Event::kCutWithTheCacheAhead, Event::kCrash,
                Event::kCutWithTheCacheBehind}},
    {.operation = Operation::kUnlink,
     .events = {Event::kSyncPoint, Event::kSyncPoint, Event::kLookup}},
    {.operation = Operation::kCreate,
     .events = {Event::kCutWithTheCacheAhead, Event::kCrash,
                Event::kCutWithTheCacheBehind}},
    {.operation = Operation::kUnlink,
     .events = {Event::kListing, Event::kFullCache, Event::kCrashInPhase3}},
    {.operation = Operation::kReplace,
     .events = {Event::kLoseBackingWrites, Event::kCutWithTheCacheAhead,
                Event::kCrashInPhase3}},
    {.operation = Operation::kUnlink,
     .events = {Event::kLoseBackingWrites, Event::kLoseBackingWrites,
                Event::kCrashInPhase3}},
    {.operation = Operation::kUnlink,
     .events = {Event::kListing, Event::kCrashInPhase3, Event::kListing}},
    {.operation = Operation::kRename,
     .events = {Event::kSyncPoint, Event::kLookup, Event::kListing}},
    {.operation = Operation::kReplace,
     .events = {Event::kSyncPoint, Event::kCutWithTheCacheBehind,
                Event::kCrashInPhase3}},
    {.operation = Operation::kCreate,
     .events = {Event::kTakeHandles, Event::kCrashInPhase3, Event::kSyncPoint}},
    {.operation = Operation::kCreate,
     .events = {Event::kCutWithTheCacheAhead, Event::kCrashInPhase3,
                Event::kListing}},
    {.operation = Operation::kUnlink,
     .events = {Event::kCutWithTheCacheBehind, Event::kSyncPoint,
                Event::kListing}},
    {.operation = Operation::kCreate,
     .events = {Event::kLookup, Event::kListing, Event::kSyncPoint}},
    {.operation = Operation::kCreate,
     .events = {Event::kSyncPoint, Event::kCrashInPhase3,
                Event::kLoseBackingWrites}},
    {.operation = Operation::kRename,
     .events = {Event::kLoseBackingWrites, Event::kCrashInPhase3,
                Event::kLoseBackingWrites}},
    {.operation = Operation::kCreate,
     .events = {Event::kCrashInPhase3, Event::kLoseBackingWrites,
                Event::kTakeHandles}},
    {.operation = Operation::kUnlink,
     .events = {Event::kCutWithTheCacheAhead, Event::kLookup,
                Event::kLoseBackingWrites}},
};

// Drawn from the seed that run_qemu passes on from DCFS_SEED, or from 1.
absl::StatusOr<std::vector<Sequence>> DrawSequences(size_t count) {
  ASSIGN_OR_RETURN(std::string cmdline, ReadFileToString("/proc/cmdline"));
  uint32_t seed = 1;
  for (std::string_view word :
       absl::StrSplit(cmdline, absl::ByAnyChar(" \n"))) {
    if (absl::ConsumePrefix(&word, "dcfs_seed=") &&
        !absl::SimpleAtoi(word, &seed)) {
      return InvalidArgumentErrorBuilder() << "dcfs_seed=" << word;
    }
  }
  LOG(INFO) << count << " sequences of the seed " << seed;
  std::mt19937 draw(seed);
  std::vector<Sequence> sequences(count);
  for (Sequence &sequence : sequences) {
    sequence.operation = kOperations.at(draw() % kOperations.size());
    for (Event &event : sequence.events) {
      event = kEvents.at(draw() % kEvents.size());
    }
  }
  return sequences;
}

// By names, types, modes and sizes alone. A read of a file through dcfs would
// mark its row as dirty, and hide what a handle is there to find.
absl::StatusOr<std::vector<std::string>> Entries(const std::string &root) {
  ASSIGN_OR_RETURN(std::vector<std::string> paths, ListTree(root));
  std::vector<std::string> entries;
  entries.reserve(paths.size());
  for (const std::string &path : paths) {
    ASSIGN_OR_RETURN(struct stat st,
                     BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
    entries.push_back(absl::StrFormat("%s %o %d", absl::StripPrefix(path, root),
                                      st.st_mode, st.st_size));
  }
  return entries;
}

absl::StatusOr<bool> HoldsADeletedFile(pid_t daemon) {
  std::string directory = absl::StrCat("/proc/", daemon, "/fd");
  ASSIGN_OR_RETURN(std::vector<std::string> numbers, ListDirectory(directory));
  for (std::string_view number : numbers) {
    // It may have closed one since the listing.
    absl::StatusOr<struct stat> st =
        syscalls::stat(absl::StrCat(directory, "/", number));
    if (st.ok() && st->st_nlink == 0) return true;
  }
  return false;
}

class FaultAceMixedTest : public CrashSequenceTest {
 protected:
  FaultAceMixedTest() : CrashSequenceTest(DCFS_BACKING_FSTYPE) {
    if (DCFS_DRAWN_SEQUENCES == 0) disks_ = Disks::kVirtio;
  }

  void ExpectSequenceHolds(const Sequence &sequence) {
    ASSERT_NO_FATAL_FAILURE(BeginQuietly());
    ASSERT_THAT(Apply(sequence.operation), IsOk());
    for (Event event : sequence.events) ASSERT_NO_FATAL_FAILURE(Make(event));
    if (!EndsRecovered(sequence.events.back())) {
      ASSERT_NO_FATAL_FAILURE(Make(Event::kCutWithTheCacheAhead));
    }
    ExpectHandlesHold();
    ExpectServedWithTimes();
  }

  void BeginQuietly() {
    ASSERT_NO_FATAL_FAILURE(Begin());
    held_.clear();
    created_ = 0;
    losing_ = false;
    ASSERT_THAT(WriteBackAll(), IsOk());
  }

  // Makes the backing filesystem write back what is in its log, by a freeze.
  // xfs would do it 50 ms from now, when the disk may lose writes. Then a read
  // after a drop of the caches finds the old blocks, and the log that xfs
  // forces on the way makes it refuse the mount after the cut.
  absl::Status WriteBackAll() const {
    ASSIGN_OR_RETURN(FrozenFilesystem source,
                     FrozenFilesystem::Freeze(source_mount_));
    return source.Thaw();
  }

  bool EndsRecovered(Event last) const {
    if (last == Event::kCrash || last == Event::kCrashInPhase3) return !losing_;
    return last == Event::kCutWithTheCacheAhead ||
           last == Event::kCutWithTheCacheBehind;
  }

  void Make(Event event) {
    switch (event) {
      case Event::kCrash:
        ASSERT_THAT(Take(), IsOk());
        ASSERT_THAT(mount_->Crash(), IsOk());
        ASSERT_NO_FATAL_FAILURE(ExpectARestartHolds());
        return;
      case Event::kCrashInPhase3:
        ASSERT_NO_FATAL_FAILURE(CrashInPhase3());
        return;
      case Event::kCutWithTheCacheAhead:
        ASSERT_THAT(Take(), IsOk());
        // In a directory that nothing else has made dirty.
        ASSERT_THAT(WriteFile(Served(NewName("/t/z/"))), IsOk());
        ASSERT_NO_FATAL_FAILURE(Cut());
        return;
      case Event::kCutWithTheCacheBehind:
        ASSERT_THAT(Take(), IsOk());
        ASSERT_THAT(Syncfs(source_mount_), IsOk());
        ASSERT_NO_FATAL_FAILURE(Cut());
        return;
      case Event::kFullCache:
        ASSERT_NO_FATAL_FAILURE(CreateWithAFullCache());
        return;
      case Event::kLookup:
        ASSERT_THAT(DropKernelCaches(), IsOk());
        LookUpNames();
        return;
      case Event::kListing:
        ASSERT_THAT(DropKernelCaches(), IsOk());
        ASSERT_THAT(ListTree(mount_point_), IsOk());
        return;
      case Event::kSyncPoint:
        // Not while the disk loses writes: it says that it is synced, and dcfs
        // forgets what is dirty. Such a disk is outside the design.
        if (losing_) return;
        ASSERT_THAT(SyncPoint(), IsOk());
        ASSERT_THAT(WriteBackAll(), IsOk());
        return;
      case Event::kTakeHandles:
        LookUpNames();
        ASSERT_THAT(Take(), IsOk());
        return;
      case Event::kLoseBackingWrites:
        ASSERT_THAT(LoseBackingWrites(), IsOk());
        return;
    }
    LOG(FATAL) << "no such event";
  }

  absl::Status LoseBackingWrites() {
    losing_ = true;
    return backing_disk_->DropWrites();
  }

  static absl::Status Syncfs(const std::string &mount_point) {
    ASSIGN_OR_RETURN(FileDescriptor filesystem,
                     BackingOpenat(DirFd::kCwd, mount_point, O_RDONLY));
    return BackingSyncfs(filesystem);
  }

  // Before every crash and cut.
  absl::Status Take() {
    ASSIGN_OR_RETURN(std::vector<HeldHandle> taken,
                     TakeHandles(mount_point_, Backing(""), "/t"));
    held_.insert(held_.end(), std::make_move_iterator(taken.begin()),
                 std::make_move_iterator(taken.end()));
    return absl::OkStatus();
  }

  void ExpectHandlesHold() const {
    ASSERT_THAT(held_, Not(IsEmpty()));
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> problems,
                         HandleProblems(mount_point_, Backing(""), held_));
    EXPECT_THAT(problems, IsEmpty());
  }

  void Cut() {
    ASSERT_NO_FATAL_FAILURE(CutAndRestart());
    losing_ = false;
    ExpectRecovered();
  }

  // With the daemon gone.
  void ExpectARestartHolds() {
    mount_.reset();
    ASSERT_THAT(Start(), IsOk());
    ExpectRecovered();
  }

  // The handles first. Nothing here syncs the backing filesystem, which the
  // sequence did not ask for.
  void ExpectRecovered() const {
    ASSERT_THAT(DropKernelCaches(), IsOk());
    ExpectHandlesHold();
    ASSERT_THAT(DropKernelCaches(), IsOk());
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> backing,
                         Entries(Backing("")));
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> served,
                         Entries(mount_point_));
    EXPECT_THAT(served, ContainerEq(backing));
  }

  // A name that this sequence has not created.
  std::string NewName(std::string_view directory) {
    return absl::StrCat(directory, "new", created_++);
  }

  // Of every name that a sequence uses, there or not, and of the next new ones.
  void LookUpNames() const {
    for (std::string_view name : {"/t", "/t/a", "/t/b", "/t/n", "/t/m", "/t/l",
                                  "/t/r", "/t/e", "/t/z", "/t/e/a", "/t/e/x"}) {
      Lookup(Served(name));
    }
    for (int i = 0; i <= created_; ++i) {
      Lookup(Served(absl::StrCat("/t/new", i)));
      Lookup(Served(absl::StrCat("/t/z/new", i)));
    }
  }

  // Before a freeze of the backing filesystem. dcfs closes a deleted file at
  // its FORGET, and the freeze would hold that close, and with it every
  // request, before the one that the test wants held.
  absl::StatusOr<pid_t> DaemonWithNoDeletedFile() const {
    ASSIGN_OR_RETURN(pid_t daemon, mount_->Running());
    bool holds = true;
    while (holds) {
      // Served after the FORGETs before it.
      RETURN_IF_ERROR(syscalls::statfs(kFaultyMount).status());
      ASSIGN_OR_RETURN(holds, HoldsADeletedFile(daemon));
    }
    // A descriptor is gone before its close is done.
    RETURN_IF_ERROR(syscalls::statfs(kFaultyMount).status());
    return daemon;
  }

  // Makes the disk healthy for a freeze of the filesystem, as a btrfs whose
  // writes are lost turns read-only at one. `LoseAgain` is for when the freeze
  // has it. Nothing has written in between.
  absl::Status HealForAFreeze() const {
    return losing_ ? backing_disk_->Heal() : absl::OkStatus();
  }
  absl::Status LoseAgain() const {
    return losing_ ? backing_disk_->DropWrites() : absl::OkStatus();
  }

  void CreateWithAFullCache() {
    std::string fill = absl::StrCat(kFaultyCache, "/fill");
    std::string created = NewName("/t/");
    ASSERT_THAT(ListDirectory(Served("/t")), IsOk());
    ASSERT_OK_AND_ASSIGN(pid_t daemon, DaemonWithNoDeletedFile());
    ASSERT_THAT(HealForAFreeze(), IsOk());
    // As enospc_cache_test has it.
    EXPECT_THAT(
        OutcomeOfHeldChange(
            source_mount_, daemon, [&] { return WriteFile(Served(created)); },
            [&]() -> absl::Status {
              RETURN_IF_ERROR(LoseAgain());
              return FillFilesystem(fill);
            }),
        IsOkAndHolds("EEXIST"));
    EXPECT_EQ(Lookup(Backing(created)), "ok");
    RemoveAll(fill);
    // So that the space is free, and of this filesystem alone.
    ASSERT_THAT(Syncfs(std::string(kFaultyCache)), IsOk());
  }

  void CrashInPhase3() {
    ASSERT_THAT(Take(), IsOk());
    std::string created = NewName("/t/");
    ASSERT_THAT(ListDirectory(Served("/t")), IsOk());
    ASSERT_OK_AND_ASSIGN(pid_t daemon, DaemonWithNoDeletedFile());
    ASSERT_THAT(HealForAFreeze(), IsOk());
    std::unique_ptr<HeldChange> held;
    ASSERT_OK_AND_ASSIGN(FrozenFilesystem cache,
                         HoldBeforePhase3(
                             source_mount_, std::string(kFaultyCache), daemon,
                             [&] { return WriteFile(Served(created)); },
                             [this] { return LoseAgain(); }, held));
    EXPECT_EQ(Lookup(Backing(created)), "ok");
    // It dies once the freeze lets it go, before it commits.
    ASSERT_THAT(mount_->Kill(), IsOk());
    ASSERT_THAT(cache.Thaw(), IsOk());
    ASSERT_THAT(mount_->Crash(), IsOk());
    EXPECT_THAT(held->Outcome(), IsOkAndHolds(Not("ok")));
    ASSERT_NO_FATAL_FAILURE(ExpectARestartHolds());
  }

  std::string mount_point_{kFaultyMount};
  std::string source_mount_{kFaultySource};
  std::vector<HeldHandle> held_;
  // How many names NewName() gave.
  int created_ = 0;
  // Whether the backing filesystem's disk loses writes.
  bool losing_ = false;
};

TEST_F(FaultAceMixedTest, EverySequenceHolds) {
  std::vector<Sequence> sequences(std::begin(kListed), std::end(kListed));
  size_t drawn = DCFS_DRAWN_SEQUENCES;
  if (drawn > 0) {
    ASSERT_OK_AND_ASSIGN(sequences, DrawSequences(drawn));
  }
  for (const Sequence &sequence : sequences) {
    SCOPED_TRACE(NameOf(sequence));
    LOG(INFO) << NameOf(sequence);
    ASSERT_NO_FATAL_FAILURE(ExpectSequenceHolds(sequence));
  }
}

// The witness: dcfs opens the handle of a file that is gone, as it was removed
// behind dcfs, whose cache still has it.
TEST_F(FaultAceMixedTest, AHandleOfAFileThatIsGoneIsSeen) {
  ASSERT_NO_FATAL_FAILURE(Begin());
  LookUpNames();
  ASSERT_THAT(Take(), IsOk());
  ExpectHandlesHold();
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Backing("/t/a"), 0), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> problems,
                       HandleProblems(mount_point_, Backing(""), held_));
  EXPECT_THAT(problems, ElementsAre(HasSubstr("/t/a opened an object")));
}

}  // namespace
}  // namespace dcfs
