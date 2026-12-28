// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The model's abstraction of the cache database's durability
// (formal/README.md, "Abstractions"; formal/durability.tla), against what
// SQLite leaves on a disk that reorders writes: a power loss leaves the
// database in the state after some commit since the last synced one. How:
// test/qemu/README.md, "The cache database's durability".
#include <fcntl.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/functional/any_invocable.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/dm_device.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/crash_epochs.h"
#include "test/qemu/durability_oracle.h"
#include "test/qemu/guest/attached_strace.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/frozen_request.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/loop_disk.h"
#include "test/qemu/judge_summary.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::Contains;
using ::testing::Each;
using ::testing::Field;
using ::testing::Ge;
using ::testing::Gt;
using ::testing::IsEmpty;
using ::testing::Le;
using ::testing::Not;
using ::testing::Optional;
using ::testing::SizeIs;

// The cache's filesystem.
std::string_view Fstype() { return DCFS_CACHE_FSTYPE; }
constexpr bool kShortScript = DCFS_SHORT_SCRIPT;

constexpr std::string_view kSrc = "/src";
constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kCacheDir = "/cache";
constexpr std::string_view kDatabase = "/cache/dcfs.db";
constexpr std::string_view kWal = "/cache/dcfs.db-wal";
// A tmpfs, for the disks made here and the databases read back.
constexpr std::string_view kImages = "/images";
constexpr std::string_view kCrashStates = "/test/data/crash_states";
constexpr std::string_view kReplayLog = "/test/data/replay-log";
constexpr std::string_view kTestutil = "/test/data/testutil";

// chosen: more than the script writes, and than a state's changes. The files
// are sparse, and take the memory of what is written alone.
constexpr off_t kImageBytes = off_t{256} << 20;
// A device-mapper table counts sectors of 512 bytes.
constexpr uint64_t kSectorBytes = 512;
constexpr uint64_t kBlockBytes = 4096;

// chosen: how many states to judge, shared by the epochs that are left, and
// the least of one.
constexpr size_t kBudget = kShortScript ? 500 : 1500;
constexpr size_t kLeastShare = 16;
constexpr size_t kExhaustive = 64;

// What `argv` prints, or an error with it.
absl::StatusOr<std::string> OutputOf(const std::vector<std::string> &argv) {
  ASSIGN_OR_RETURN(ProgramRun run,
                   RunProgram(argv.front(), argv, Capture::kOutput));
  if (run.wait_status == 0) return std::move(run.output);
  return InternalErrorBuilder()
         << absl::StrJoin(argv, " ") << " "
         << DescribeWaitStatus(run.wait_status) << ": " << run.output;
}

absl::StatusOr<std::string> OutputOfCrashStates(std::vector<std::string> argv) {
  argv.insert(argv.begin(), std::string(kCrashStates));
  return OutputOf(argv);
}

// The value of `key` in a line of "<key>=<value>" words.
absl::StatusOr<std::string> ValueIn(std::string_view line,
                                    std::string_view key) {
  for (std::string_view word :
       absl::StrSplit(absl::StripAsciiWhitespace(line), ' ')) {
    if (absl::ConsumePrefix(&word, key) && absl::ConsumePrefix(&word, "=")) {
      return std::string(word);
    }
  }
  return InternalErrorBuilder() << "no " << key << " in " << line;
}

absl::StatusOr<int64_t> NumberIn(std::string_view line, std::string_view key) {
  ASSIGN_OR_RETURN(std::string value, ValueIn(line, key));
  int64_t number = 0;
  if (!absl::SimpleAtoi(value, &number)) {
    return InternalErrorBuilder() << key << " is no number in " << line;
  }
  return number;
}

// The database that SQLite recovers from `database` and its WAL, both of which
// it changes: every frame recovered is then in it, page for page.
absl::StatusOr<std::string> Recovered(const std::string &database) {
  RETURN_IF_ERROR(OutputOfCrashStates({"db-fingerprint", database}).status());
  return ReadFileToString(database);
}

std::string WalOf(std::string_view database) {
  return absl::StrCat(database, "-wal");
}

absl::Status Fsync(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, path, O_RDONLY));
  return BackingFsync(file);
}

// One of the workers that judge states at once: a snapshot of the replayed
// disk, and where it is mounted and read.
class Judge {
 public:
  // What each reads and none changes.
  struct Replay {
    std::string disk;
    std::string log;
    uint64_t sectors = 0;
  };

  static absl::StatusOr<Judge> Make(size_t number, Replay replay) {
    Judge judge;
    judge.name_ = absl::StrCat("judge", number);
    judge.replay_ = std::move(replay);
    judge.mountpoint_ = absl::StrCat("/", judge.name_);
    judge.database_ = absl::StrCat(kImages, "/", judge.name_, ".db");
    RETURN_IF_ERROR(Mkdir(judge.mountpoint_));
    ASSIGN_OR_RETURN(
        judge.changes_,
        LoopOver(absl::StrCat(kImages, "/", judge.name_), kImageBytes));
    return judge;
  }

  // Judges the state in which `entries` of the log have landed on the replayed
  // disk. The rest of `result` is given.
  StateResult Verdict(const ReferenceStates &reference,
                      const std::vector<std::string> &entries,
                      StateResult result) const {
    result.entries = absl::StrJoin(entries, " ");
    absl::Status copied = CopyDatabase(entries, result);
    if (!copied.ok()) {
      result.detail = copied.ToString();
      return result;
    }
    if (absl::StatusOr<std::string> info =
            OutputOfCrashStates({"wal-info", WalOf(database_)});
        info.ok()) {
      result.info = absl::StripAsciiWhitespace(*info);
    }
    absl::StatusOr<std::string> recovered = Recovered(database_);
    if (!recovered.ok()) {
      result.outcome = Outcome::kNoDatabase;
      result.detail = recovered.status().ToString();
      return result;
    }
    ReferenceStates::Verdict verdict =
        reference.Judge(*recovered, result.bound);
    result.outcome = verdict.outcome;
    result.first = verdict.first;
    result.last = verdict.last;
    return result;
  }

 private:
  Judge() = default;

  // Makes the state and copies its database and WAL out. Sets the outcome for
  // one that does not mount or has no database.
  absl::Status CopyDatabase(const std::vector<std::string> &entries,
                            StateResult &result) const {
    // N: the changes are forgotten with the device, and 8 is their unit in
    // sectors (Documentation/admin-guide/device-mapper/snapshot.rst).
    ASSIGN_OR_RETURN(
        DmDevice snapshot,
        DmDevice::Create(name_, replay_.sectors, "snapshot",
                         absl::StrCat(replay_.disk, " ", changes_, " N 8")));
    absl::Status copied = CopyFrom(snapshot, entries, result);
    absl::Status removed = snapshot.Remove();
    if (removed.ok()) return copied;
    result.outcome = Outcome::kError;
    // A snapshot that is still mounted can't be removed: its unmount says why.
    if (copied.ok()) return removed;
    return absl::StatusBuilder(copied) << "; then " << removed;
  }

  absl::Status CopyFrom(const DmDevice &snapshot,
                        const std::vector<std::string> &entries,
                        StateResult &result) const {
    if (!entries.empty()) {
      std::vector<std::string> argv = {"log-apply", replay_.log,
                                       snapshot.path()};
      argv.insert(argv.end(), entries.begin(), entries.end());
      RETURN_IF_ERROR(OutputOfCrashStates(std::move(argv)).status());
    }
    // xfs refuses to mount a second filesystem of one UUID, as the snapshots
    // that are mounted at once are.
    absl::Status mounted = BackingMount(snapshot.path().c_str(), mountpoint_,
                                        std::string(Fstype()).c_str(), 0,
                                        Fstype() == "xfs" ? "nouuid" : nullptr);
    if (!mounted.ok()) {
      result.outcome = Outcome::kNoMount;
      return mounted;
    }
    absl::Status copied = CopyMounted();
    if (!copied.ok()) {
      result.outcome = Outcome::kNoDatabase;
      result.detail = copied.ToString();
    }
    absl::Status unmounted = BackingUmount2(mountpoint_, 0);
    if (unmounted.ok()) return copied;
    result.outcome = Outcome::kError;
    return unmounted;
  }

  // A child copies each file. While a file of the snapshot is open here, a
  // child that another worker forks has it open too until its exec, and the
  // snapshot can't be unmounted.
  absl::Status CopyMounted() const {
    std::string mounted = absl::StrCat(mountpoint_, "/dcfs.db");
    RETURN_IF_ERROR(RunCommand({"/bin/cp", mounted, database_}));
    absl::Status wal =
        BackingFstatat(DirFd::kCwd, WalOf(mounted), AT_SYMLINK_NOFOLLOW)
            .status();
    // A state may have none.
    if (StatusToErrno(wal) == ENOENT) return WriteFile(WalOf(database_));
    RETURN_IF_ERROR(wal);
    return RunCommand({"/bin/cp", WalOf(mounted), WalOf(database_)});
  }

  std::string name_;
  Replay replay_;
  std::string mountpoint_;
  std::string database_;
  std::string changes_;
};

// How dcfs's rules make an operation's commits durable.
enum class Durability {
  // Its phase 1 names an inode that is not durably dirty: the first create,
  // mkdir or setattr since the start or a sync point in a directory or of an
  // inode.
  kSynced,
  // Every inode that it names is durably dirty already.
  kNormal,
  // It makes no commit of dcfs's, or no rule says.
  kNoRule,
};

struct Step {
  std::string name;
  Durability durability = Durability::kNoRule;
  // The cache's durable points that it makes: an FSYNC's or a sync point's, if
  // anything was committed since the last one.
  int64_t durable_points = 0;
  absl::AnyInvocable<absl::Status() const> run;
};

std::string Mnt(std::string_view path) { return absl::StrCat(kMnt, "/", path); }

absl::AnyInvocable<absl::Status() const> Create(
    const std::string &directory, const std::vector<std::string> &names) {
  return [directory, names]() -> absl::Status {
    for (const std::string &name : names) {
      RETURN_IF_ERROR(WriteFile(Mnt(absl::StrCat(directory, "/", name))));
    }
    return absl::OkStatus();
  };
}

absl::AnyInvocable<absl::Status() const> Unlink(const std::string &file) {
  return [file] { return BackingUnlinkat(DirFd::kCwd, Mnt(file), 0); };
}

absl::AnyInvocable<absl::Status() const> List(
    const std::vector<std::string> &directories) {
  return [directories]() -> absl::Status {
    for (const std::string &directory : directories) {
      RETURN_IF_ERROR(ListDirectory(Mnt(directory)).status());
    }
    return absl::OkStatus();
  };
}

// A sync point at a request made with the kernel's expiry at zero: dcfs's
// follow the kernel's writeback (row F1062).
absl::Status SyncPoint() {
  return RunCommand({std::string(kTestutil), "sync-point", std::string(kMnt),
                     "--", "/bin/stat", "-f", std::string(kMnt)});
}

// Writes back every dirty page and metadata buffer of the cache's filesystem,
// xfs's AGF and AGI among them, under a FLUSH of its own.
absl::Status WriteBackCache() {
  ASSIGN_OR_RETURN(FrozenFilesystem frozen,
                   FrozenFilesystem::Freeze(std::string(kCacheDir)));
  return frozen.Thaw();
}

// A FLUSH of the cache's disk that writes none of the WAL. The mark of the
// operation before it is then logged before this FLUSH and its WAL pages after
// it, so that some states lose a completed operation, whatever the
// filesystem's own journal timer does.
absl::Status FlushCache() {
  std::string other = absl::StrCat(kCacheDir, "/flush");
  RETURN_IF_ERROR(WriteFile(other, "flush\n"));
  return Fsync(other);
}

absl::Status SetXattr() {
  constexpr std::array<uint8_t, 1> kValue = {'v'};
  return BackingSetxattr(Mnt("d4/keep"), "user.k", kValue, 0);
}

// Each script ends with an unlink of a file both of whose inodes are durably
// dirty, whose normal commits reach the disk only when the cache is unmounted.
std::vector<Step> ShortScript() {
  using enum Durability;
  std::vector<Step> steps;
  steps.push_back({.name = "warm",
                   .durability = kNoRule,
                   .durable_points = 0,
                   .run = List({"d1", "d3"})});
  steps.push_back({.name = "create d1/a",
                   .durability = kSynced,
                   .durable_points = 0,
                   .run = Create("d1", {"a"})});
  steps.push_back({.name = "create d1/b",
                   .durability = kNormal,
                   .durable_points = 0,
                   .run = Create("d1", {"b"})});
  steps.push_back({.name = "unlink d1/a",
                   .durability = kNormal,
                   .durable_points = 0,
                   .run = Unlink("d1/a")});
  steps.push_back({.name = "fsync d1/b",
                   .durability = kNoRule,
                   .durable_points = 1,
                   .run = [] { return Fsync(Mnt("d1/b")); }});
  steps.push_back({.name = "sync point",
                   .durability = kNormal,
                   .durable_points = 1,
                   .run = SyncPoint});
  steps.push_back({.name = "create d3/t1-t3",
                   .durability = kSynced,
                   .durable_points = 0,
                   .run = Create("d3", {"t1", "t2", "t3"})});
  steps.push_back({.name = "unlink d3/t1",
                   .durability = kNormal,
                   .durable_points = 0,
                   .run = Unlink("d3/t1")});
  steps.push_back({.name = "flush the cache's disk",
                   .durability = kNoRule,
                   .durable_points = 0,
                   .run = FlushCache});
  return steps;
}

std::vector<Step> FullScript() {
  using enum Durability;
  std::vector<Step> steps;
  steps.push_back({.name = "warm",
                   .durability = kNoRule,
                   .durable_points = 0,
                   .run = List({"d1", "d2", "d3", "d4", "d5"})});
  steps.push_back({.name = "create d1/a",
                   .durability = kSynced,
                   .durable_points = 0,
                   .run = Create("d1", {"a"})});
  steps.push_back({.name = "create d1/b",
                   .durability = kNormal,
                   .durable_points = 0,
                   .run = Create("d1", {"b"})});
  steps.push_back({.name = "mkdir d2/x",
                   .durability = kSynced,
                   .durable_points = 0,
                   .run = [] { return Mkdir(Mnt("d2/x")); }});
  // A created file is born dirty, so several creates in a directory make one
  // synced commit.
  steps.push_back({.name = "create d3/f1-f4",
                   .durability = kSynced,
                   .durable_points = 0,
                   .run = Create("d3", {"f1", "f2", "f3", "f4"})});
  steps.push_back({.name = "unlink d1/a",
                   .durability = kNormal,
                   .durable_points = 0,
                   .run = Unlink("d1/a")});
  steps.push_back({.name = "rename d1/b to d1/c",
                   .durability = kNormal,
                   .durable_points = 0,
                   .run = [] {
                     return BackingRenameat2(DirFd::kCwd, Mnt("d1/b"),
                                             DirFd::kCwd, Mnt("d1/c"), 0);
                   }});
  // The filesystem writes the WAL back alone, as it may at any time.
  steps.push_back({.name = "write the WAL back",
                   .durability = kNoRule,
                   .durable_points = 0,
                   .run = [] { return Fsync(kWal); }});
  steps.push_back({.name = "write the cache back",
                   .durability = kNoRule,
                   .durable_points = 0,
                   .run = WriteBackCache});
  steps.push_back({.name = "create d3/g1-g2",
                   .durability = kNormal,
                   .durable_points = 0,
                   .run = Create("d3", {"g1", "g2"})});
  // No sync point: d3 stays durably dirty.
  steps.push_back({.name = "fsync d3/g1",
                   .durability = kNoRule,
                   .durable_points = 1,
                   .run = [] { return Fsync(Mnt("d3/g1")); }});
  steps.push_back({.name = "create d3/g3",
                   .durability = kNormal,
                   .durable_points = 0,
                   .run = Create("d3", {"g3"})});
  steps.push_back({.name = "sync point",
                   .durability = kNormal,
                   .durable_points = 1,
                   .run = SyncPoint});
  steps.push_back({.name = "create d3/g4",
                   .durability = kSynced,
                   .durable_points = 0,
                   .run = Create("d3", {"g4"})});
  steps.push_back({.name = "write d4/w",
                   .durability = kSynced,
                   .durable_points = 0,
                   .run = [] { return WriteFile(Mnt("d4/w"), "data\n"); }});
  steps.push_back({.name = "chmod d4/keep",
                   .durability = kSynced,
                   .durable_points = 0,
                   .run = [] {
                     return BackingFchmodat(DirFd::kCwd, Mnt("d4/keep"),
                                            S_IRUSR | S_IWUSR, 0);
                   }});
  steps.push_back({.name = "setxattr d4/keep",
                   .durability = kNormal,
                   .durable_points = 0,
                   .run = SetXattr});
  // Now with commits that are still in the page cache. (Not before an fsync or
  // a sync point, to which it would leave nothing of the WAL to write.)
  steps.push_back({.name = "write the cache back again",
                   .durability = kNoRule,
                   .durable_points = 0,
                   .run = WriteBackCache});
  // The mkdir made x dirty in a normal commit, and no phase 1 has named it.
  steps.push_back({.name = "rmdir d2/x",
                   .durability = kSynced,
                   .durable_points = 0,
                   .run = [] {
                     return BackingUnlinkat(DirFd::kCwd, Mnt("d2/x"),
                                            AT_REMOVEDIR);
                   }});
  steps.push_back({.name = "create d5/t1-t6",
                   .durability = kSynced,
                   .durable_points = 0,
                   .run = Create("d5", {"t1", "t2", "t3", "t4", "t5", "t6"})});
  steps.push_back({.name = "unlink d5/t1",
                   .durability = kNormal,
                   .durable_points = 0,
                   .run = Unlink("d5/t1")});
  steps.push_back({.name = "flush the cache's disk",
                   .durability = kNoRule,
                   .durable_points = 0,
                   .run = FlushCache});
  return steps;
}

class SqliteDurabilityTest : public ::testing::Test {
 protected:
  void SetUp() override {
    // Only the script's own sync points are to come.
    ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
    quiet_.emplace(std::move(quiet));
    for (std::string_view dir : {kSrc, kMnt, kCacheDir, kImages}) {
      if (absl::Status made = Mkdir(dir); StatusToErrno(made) != EEXIST) {
        ASSERT_THAT(made, IsOk());
      }
    }
    ASSERT_THAT(BackingMount("images", kImages, "tmpfs", 0, "size=1g"), IsOk());
    ASSERT_THAT(BackingMount("/dev/dcfs-scsi/sdc", kSrc, DCFS_SOURCE_FSTYPE, 0,
                             nullptr),
                IsOk());
    for (std::string_view dir : {"d0", "d1", "d2", "d3", "d4", "d5"}) {
      std::string path = absl::StrCat(kSrc, "/", dir);
      ASSERT_THAT(Mkdir(path), IsOk());
      ASSERT_THAT(WriteFile(absl::StrCat(path, "/keep"), "keep\n"), IsOk());
    }
    ASSERT_THAT(MakeDisks(), IsOk());
  }

  void TearDown() override {
    if (HasFailure() && mount_ != nullptr) {
      absl::StatusOr<std::string> said = mount_->Log();
      LOG(INFO) << "dcfs said:\n"
                << (said.ok() ? *said : said.status().ToString());
    }
  }

  absl::Status MakeDisks() {
    constexpr std::string_view kDevice = "/dev/dcfs-scsi/sdd";
    ASSIGN_OR_RETURN(uint64_t bytes, BytesOf(kDevice));
    replay_.sectors = bytes / kSectorBytes;
    std::string replay = absl::StrCat(kImages, "/replay");
    // It starts as the cache's disk is before its log starts.
    RETURN_IF_ERROR(
        OutputOfCrashStates({"copy-sparse", std::string(kDevice), replay})
            .status());
    ASSIGN_OR_RETURN(replay_.disk, LoopOver(replay, static_cast<off_t>(bytes)));
    ASSIGN_OR_RETURN(replay_.log,
                     LoopOver(absl::StrCat(kImages, "/log"), kImageBytes));
    ASSIGN_OR_RETURN(changes_,
                     LoopOver(absl::StrCat(kImages, "/changes"), kImageBytes));
    ASSIGN_OR_RETURN(DmDevice logged,
                     DmDevice::Create("logged", replay_.sectors, "log-writes",
                                      absl::StrCat(kDevice, " ", replay_.log)));
    logged_ = std::make_unique<DmDevice>(std::move(logged));
    return BackingMount(logged_->path().c_str(), kCacheDir,
                        std::string(Fstype()).c_str(), 0, nullptr);
  }

  absl::Status StartDcfs() {
    daemon_ = {.counters = absl::StrCat(kImages, "/counters"),
               .mount = std::string(kMnt)};
    RETURN_IF_ERROR(CountInto(daemon_.counters));
    ASSIGN_OR_RETURN(mount_,
                     StartDcfsMount({.source = std::string(kSrc),
                                     .mountpoint = std::string(kMnt),
                                     .cache_db = std::string(kDatabase)}));
    ASSIGN_OR_RETURN(daemon_.pid, mount_->Running());
    return absl::OkStatus();
  }

  static absl::StatusOr<std::string> WalField(std::string_view field) {
    ASSIGN_OR_RETURN(std::string info,
                     OutputOfCrashStates({"wal-info", std::string(kWal)}));
    return ValueIn(info, field);
  }

  // Creates files until SQLite has checkpointed its WAL, at 1000 frames, and
  // started it again. From then on each frame overwrites an older one in
  // place: the file does not grow, which the filesystem's journal would order,
  // so that the disk's reordering of the frames reaches SQLite's recovery.
  absl::Status RestartWal() {
    RETURN_IF_ERROR(Barrier(daemon_));
    ASSIGN_OR_RETURN(std::string old_salt, WalField("salt"));
    constexpr int kMostCreates = 400;
    for (int i = 0; i < kMostCreates; ++i) {
      RETURN_IF_ERROR(WriteFile(Mnt(absl::StrCat("d0/w", i))));
      RETURN_IF_ERROR(Barrier(daemon_));
      ASSIGN_OR_RETURN(salt_, WalField("salt"));
      if (salt_ == old_salt) continue;
      LOG(INFO) << i + 1 << " creates restarted the WAL";
      return absl::OkStatus();
    }
    return InternalErrorBuilder()
           << kMostCreates << " creates did not restart the WAL";
  }

  // Records what dcfs and the WAL have after an operation, and marks the log.
  // Every request before the barrier, and what follows its reply, is then done.
  absl::Status Record(std::string_view name) {
    RETURN_IF_ERROR(Barrier(daemon_));
    ASSIGN_OR_RETURN(std::string counters, ReadFileToString(daemon_.counters));
    RETURN_IF_ERROR(Barrier(daemon_));
    ASSIGN_OR_RETURN(std::string again, ReadFileToString(daemon_.counters));
    OperationRecord record = {.name = std::string(name)};
    ASSIGN_OR_RETURN(int64_t transactions, CounterIn(counters, "transactions"));
    ASSIGN_OR_RETURN(int64_t later, CounterIn(again, "transactions"));
    ASSIGN_OR_RETURN(record.synced_transactions,
                     CounterIn(counters, "durable_transactions"));
    ASSIGN_OR_RETURN(record.durable_points,
                     CounterIn(counters, "cache_durable_points"));
    ASSIGN_OR_RETURN(int64_t later_points,
                     CounterIn(again, "cache_durable_points"));
    if (transactions != later || record.durable_points != later_points) {
      return InternalErrorBuilder()
             << name << ": a STATFS made a transaction or a durable point";
    }
    ASSIGN_OR_RETURN(std::string commits, WalField("commits"));
    if (!absl::SimpleAtoi(commits, &record.commits)) {
      return InternalErrorBuilder() << "commits=" << commits;
    }
    // A checkpoint would have rewritten the database under the reference.
    ASSIGN_OR_RETURN(std::string salt, WalField("salt"));
    if (salt != salt_) {
      return InternalErrorBuilder() << name << ": the WAL restarted";
    }
    LOG(INFO) << MarkOf(operations_.size()) << " " << name << ": commits "
              << record.commits << ", transactions " << transactions
              << ", synced " << record.synced_transactions
              << ", durable points " << record.durable_points;
    RETURN_IF_ERROR(Mark(MarkOf(operations_.size())));
    operations_.push_back(std::move(record));
    return absl::OkStatus();
  }

  static absl::Status Mark(const std::string &mark) {
    return RunCommand(
        {"/usr/sbin/dmsetup", "message", "logged", "0", "mark", mark});
  }

  // Runs the script and cuts the power after it.
  void RunScript(const std::vector<Step> &steps) {
    ASSERT_THAT(StartDcfs(), IsOk());
    std::string log = absl::StrCat(kImages, "/strace");
    {
      ASSERT_OK_AND_ASSIGN(
          AttachedStrace strace,
          AttachedStrace::Start(daemon_.pid,
                                {"-f", "-y", "-e", "signal=none", "-e",
                                 "trace=pwrite64,fsync,fdatasync", "-o", log},
                                SIGTERM));
      ASSERT_THAT(RestartWal(), IsOk());
      ASSERT_OK_AND_ASSIGN(std::string before, ReadFileToString(kDatabase));
      ASSERT_THAT(Record("start"), IsOk());
      for (const Step &step : steps) {
        ASSERT_THAT(step.run(), IsOk()) << step.name;
        ASSERT_THAT(Record(step.name), IsOk());
      }
      // As the page cache has them: every commit, synced or not.
      ASSERT_OK_AND_ASSIGN(database_, ReadFileToString(kDatabase));
      ASSERT_TRUE(database_ == before) << "a checkpoint ran";
      ASSERT_OK_AND_ASSIGN(std::string wal, ReadFileToString(kWal));
      ASSERT_THAT(WriteFile(ReferenceWal(), wal), IsOk());
      ASSERT_THAT(Mark("cut"), IsOk());
      ASSERT_THAT(mount_->Crash(), IsOk());
      mount_.reset();
    }
    ASSERT_OK_AND_ASSIGN(strace_, ReadFileToString(log));
    // Writes back what was still cached: the end of the log.
    ASSERT_THAT(BackingUmount2(kCacheDir, 0), IsOk());
    ASSERT_THAT(logged_->Remove(), IsOk());
    logged_.reset();
  }

  // Each operation's commits and durable points are those that dcfs's rules
  // say, by dcfs's own counters.
  void CheckDurability(const std::vector<Step> &steps) const {
    int synced = 0;
    int normal = 0;
    int with_durable_points = 0;
    for (size_t i = 0; i < steps.size(); ++i) {
      SCOPED_TRACE(steps[i].name);
      const OperationRecord &before = operations_[i];
      const OperationRecord &after = operations_[i + 1];
      Durability made = Durability::kNoRule;
      if (after.synced_transactions > before.synced_transactions) {
        made = Durability::kSynced;
        ++synced;
      } else if (after.commits > before.commits) {
        made = Durability::kNormal;
        ++normal;
      }
      if (steps[i].durability != Durability::kNoRule) {
        EXPECT_EQ(made, steps[i].durability);
      }
      int64_t points = after.durable_points - before.durable_points;
      EXPECT_EQ(points, steps[i].durable_points);
      if (points > 0) ++with_durable_points;
    }
    EXPECT_GE(synced, 1);
    EXPECT_GE(normal, 1);
    // An FSYNC's and a sync point's.
    EXPECT_GE(with_durable_points, 2);
  }

  static std::string ReferenceWal() {
    return absl::StrCat(kImages, "/reference-wal");
  }

  // The database after commit `commit`, before SQLite has recovered it.
  absl::StatusOr<std::string> WriteStateAfter(int64_t commit) const {
    std::string path = absl::StrCat(kImages, "/state.db");
    RETURN_IF_ERROR(WriteFile(path, database_));
    RETURN_IF_ERROR(OutputOfCrashStates({"wal-truncate", ReferenceWal(),
                                         absl::StrCat(commit), WalOf(path)})
                        .status());
    return path;
  }
  absl::StatusOr<std::string> StateAfter(int64_t commit) const {
    ASSIGN_OR_RETURN(std::string path, WriteStateAfter(commit));
    return Recovered(path);
  }

  void MakeReference() {
    ASSERT_OK_AND_ASSIGN(std::string info,
                         OutputOfCrashStates({"wal-info", ReferenceWal()}));
    EXPECT_THAT(NumberIn(info, "commits"),
                absl_testing::IsOkAndHolds(Commits()));
    ASSERT_GT(Commits(), 0);
    for (int64_t commit = 0; commit <= Commits(); ++commit) {
      ASSERT_OK_AND_ASSIGN(std::string state, StateAfter(commit));
      reference_.Add(state);
    }
    LOG(INFO) << Commits() << " commits, " << reference_.Distinct()
              << " distinct states";
  }
  int64_t Commits() const { return operations_.back().commits; }

  // Each synced transaction and durable point that dcfs counted is an fsync of
  // the WAL, right after the last frame of a commit of its operation.
  void MatchFsyncs() {
    ASSERT_OK_AND_ASSIGN(std::string commits,
                         OutputOfCrashStates({"wal-commits", ReferenceWal()}));
    std::vector<int64_t> ends;
    // "<commit> <end offset> <pages>".
    for (std::string_view line :
         absl::StrSplit(commits, '\n', absl::SkipEmpty())) {
      std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
      int64_t end = 0;
      ASSERT_THAT(fields, SizeIs(Ge(2)));
      ASSERT_TRUE(absl::SimpleAtoi(fields[1], &end)) << line;
      ends.push_back(end);
    }
    ASSERT_OK_AND_ASSIGN(syncs_, WalSyncsIn(strace_, kWal, ends));
    ASSERT_THAT(syncs_, Not(IsEmpty()));
    EXPECT_THAT(syncs_, Each(Field(&WalSync::exact, true)));
    SyncedOperations matched = MatchSyncs(operations_, syncs_);
    EXPECT_THAT(matched.mismatches, IsEmpty());
    synced_ = std::move(matched.commits);
    ASSERT_THAT(synced_, Contains(Gt(0)));
  }

  // The commits j to forge a WAL from that has lost commit j and kept the
  // normal one after it: those of the last operation that made two at least and
  // no durable one first, then the others.
  std::vector<int64_t> CommitsToLose() const {
    int64_t first = 0;
    int64_t last = 0;
    for (size_t i = 1; i < operations_.size(); ++i) {
      int64_t before = operations_[i - 1].commits;
      if (synced_[i] == 0 && operations_[i].commits >= before + 2) {
        first = before + 1;
        last = operations_[i].commits;
      }
    }
    std::vector<int64_t> commits;
    for (int64_t j = 1; j < Commits(); ++j) {
      if (absl::c_none_of(syncs_, [j](const WalSync &sync) {
            return sync.commit == j + 1;
          })) {
        commits.push_back(j);
      }
    }
    absl::c_stable_partition(commits,
                             [&](int64_t j) { return j >= first && j < last; });
    return commits;
  }

  // The first such forgery that opens as a database: one that has a table's
  // page of one commit and an index's of another proves nothing.
  absl::StatusOr<std::string> Forgery() const {
    std::string refused;
    for (int64_t lost : CommitsToLose()) {
      ASSIGN_OR_RETURN(std::string path, WriteStateAfter(0));
      absl::StatusOr<std::string> forged = OutputOfCrashStates(
          {"wal-skip", ReferenceWal(), absl::StrCat(lost), WalOf(path)});
      if (!forged.ok()) {
        absl::StrAppend(&refused, "\n", forged.status());
        continue;
      }
      absl::StatusOr<std::string> state = Recovered(path);
      if (!state.ok()) {
        absl::StrAppend(&refused, "\n", state.status());
        continue;
      }
      LOG(INFO) << "forged: commit " << lost << " lost, the next kept; "
                << *forged;
      return state;
    }
    return InternalErrorBuilder()
           << "no forgery opens as a database:" << refused;
  }

  // The oracle refuses what no power cut can leave.
  void CheckOracle() const {
    ASSERT_OK_AND_ASSIGN(std::string forged, Forgery());
    EXPECT_EQ(reference_.Judge(forged, 0).outcome, Outcome::kNoState);
    int64_t synced = *absl::c_max_element(synced_);
    ASSERT_OK_AND_ASSIGN(std::string before, StateAfter(synced - 1));
    EXPECT_EQ(reference_.Judge(before, synced).outcome, Outcome::kLost);
    ASSERT_OK_AND_ASSIGN(std::string after, StateAfter(synced));
    ReferenceStates::Verdict verdict = reference_.Judge(after, synced);
    EXPECT_EQ(verdict.outcome, Outcome::kAllowed);
    EXPECT_THAT(verdict.first, Optional(Le(synced)));
    EXPECT_THAT(verdict.last, Optional(Ge(synced)));
  }

  absl::Status ReadLog() {
    ASSIGN_OR_RETURN(listing_, OutputOfCrashStates({"log-list", replay_.log}));
    ASSIGN_OR_RETURN(log_, ParseLogList(listing_));
    ASSIGN_OR_RETURN(std::string info,
                     OutputOfCrashStates({"log-info", replay_.log}));
    ASSIGN_OR_RETURN(int64_t sector, NumberIn(info, "sectorsize"));
    block_sectors_ =
        std::max(kBlockBytes / static_cast<uint64_t>(sector), uint64_t{1});
    ASSIGN_OR_RETURN(uint64_t start, IndexOfMark(MarkOf(0)));
    ASSIGN_OR_RETURN(cut_, IndexOfMark("cut"));
    for (const LogEntry &entry : log_) {
      if (entry.index > start && entry.flush) flushes_.push_back(entry.index);
    }
    LOG(INFO) << log_.size() << " entries, " << flushes_.size()
              << " FLUSHes after the start";
    if (flushes_.size() >= 2) return absl::OkStatus();
    return InternalErrorBuilder() << "fewer than two FLUSHes";
  }

  absl::StatusOr<uint64_t> IndexOfMark(std::string_view mark) const {
    auto entry = absl::c_find_if(
        log_, [mark](const LogEntry &one) { return one.mark == mark; });
    if (entry != log_.end()) return entry->index;
    return InternalErrorBuilder() << "the log has no mark " << mark;
  }

  // A result for a state of the epoch [from, to), with nothing judged.
  StateResult Unjudged(std::string name, uint64_t from, uint64_t to) const {
    CommitBounds bounds = BoundsOf(log_, operations_, synced_, from, to);
    StateResult result;
    result.name = std::move(name);
    result.bound = bounds.lower;
    result.acked = bounds.acked;
    result.upper = bounds.upper;
    result.in_script = to < cut_;
    return result;
  }

  // Judges the states of one epoch, those of the replayed disk as it is first:
  // every entry before the epoch's FLUSH.
  void JudgeEpoch(uint64_t from, uint64_t to, const CrashEpoch &epoch) {
    std::vector<CrashState> states = {{.kind = "prefix", .entries = {}}};
    states.insert(states.end(), epoch.states.begin(), epoch.states.end());
    std::vector<StateResult> results(states.size());
    std::vector<std::thread> workers;
    workers.reserve(judges_.size());
    for (size_t worker = 0; worker < judges_.size(); ++worker) {
      workers.emplace_back([&, worker] {
        for (size_t i = worker; i < states.size(); i += judges_.size()) {
          results[i] = judges_[worker].Verdict(
              reference_, states[i].entries,
              Unjudged(absl::StrCat(from, "-", states[i].kind, "-", i), from,
                       to));
        }
      });
    }
    for (std::thread &worker : workers) worker.join();
    Report(results, from, to);
  }

  void Report(const std::vector<StateResult> &results, uint64_t from,
              uint64_t to) {
    std::vector<std::string> violations;
    for (const StateResult &result : results) {
      std::string why = Violation(result);
      if (!why.empty()) {
        violations.push_back(absl::StrCat(result.name, ": ", why));
      }
    }
    if (!violations.empty()) {
      ADD_FAILURE() << absl::StrJoin(violations, "\n") << "\n"
                    << absl::StrJoin(
                           EntryLines(listing_, static_cast<int64_t>(from),
                                      static_cast<int64_t>(to)),
                           "\n");
    }
    results_.insert(results_.end(), results.begin(), results.end());
  }

  // Both replayers, crash_states and xfstests' replay-log, leave the same disk
  // after the epoch, or the states judged are not the log's. This brings the
  // replayed disk to the epoch's end.
  absl::Status ReplayEpoch(uint64_t from, uint64_t to) const {
    return OutputOfCrashStates({"log-cross-check", replay_.log, replay_.disk,
                                changes_, absl::StrCat(from), absl::StrCat(to),
                                "/usr/sbin/dmsetup", std::string(kReplayLog),
                                "/dev/mapper", "cross"})
        .status();
  }

  void JudgeEpochs() {
    // One for each CPU: nearly all of the test's time goes here.
    size_t workers = std::max(std::thread::hardware_concurrency(), 1U);
    for (size_t i = 0; i < workers; ++i) {
      ASSERT_OK_AND_ASSIGN(Judge judge, Judge::Make(i, replay_));
      judges_.push_back(std::move(judge));
    }
    ASSERT_THAT(
        RunCommand({std::string(kReplayLog), "--log", replay_.log, "--replay",
                    replay_.disk, "--no-discard", "--start-entry", "0",
                    "--limit", absl::StrCat(flushes_.front())}),
        IsOk());
    size_t left = kBudget;
    for (size_t i = 0; i < flushes_.size(); ++i) {
      uint64_t from = flushes_[i];
      uint64_t to = i + 1 < flushes_.size() ? flushes_[i + 1] : log_.size();
      CrashEpoch epoch = StatesOfEpoch(
          log_, from, to,
          {.share = std::max(left / (flushes_.size() - i), kLeastShare),
           .exhaustive = kExhaustive,
           .block_sectors = block_sectors_,
           .seed = 1});
      LOG(INFO) << "epoch [" << from << ", " << to << "): " << epoch.fua_writes
                << " FUA writes, " << epoch.ordinary_writes << " ordinary, "
                << epoch.states.size() << " states, " << epoch.torn << " torn, "
                << (epoch.exhaustive ? "every subset" : "a sample");
      JudgeEpoch(from, to, epoch);
      left -= std::min(left, epoch.states.size());
      EXPECT_THAT(ReplayEpoch(from, to), IsOk());
    }
  }

  // The whole log recovers the last commit's state, and the states judged hold
  // what the model allows and dcfs must bear.
  void CheckWhatWasReached() {
    StateResult full = judges_.front().Verdict(
        reference_, {}, Unjudged("full log", log_.size(), log_.size()));
    EXPECT_THAT(full.last, Optional(Commits()));
    Report({full}, flushes_.back(), log_.size());
    JudgeSummary summary = Summarize(results_);
    LOG(INFO) << summary.states << " states, " << summary.lost_acked
              << " lost a commit of a completed operation; "
              << absl::StrJoin(SummaryLines(summary), "\n");
    EXPECT_GT(summary.lost_acked, 0);
    // A WAL that kept a frame after one that had not landed, or the reordering
    // never reached SQLite. btrfs writes a frame to a new extent, which only
    // the log tree's commit at the epoch's FLUSH makes a part of the file.
    if (Fstype() != "btrfs") EXPECT_GT(summary.reach_gap_script, 0);
  }

  // The count that `sql` selects from the cache.
  static absl::StatusOr<int64_t> CountInCache(std::string_view sql) {
    ASSIGN_OR_RETURN(std::string count,
                     OutputOf({std::string(kTestutil), "sql",
                               std::string(kDatabase), std::string(sql)}));
    int64_t number = 0;
    if (!absl::SimpleAtoi(count, &number)) {
      return InternalErrorBuilder() << sql << ": " << count;
    }
    return number;
  }

  // dcfs starts over the replayed cache, and serves what the source has.
  void RestartOverTheLog() {
    constexpr std::string_view kDirtyInodes =
        "SELECT count(*) FROM inodes WHERE id IN (SELECT inode FROM dirty)";
    ASSERT_THAT(BackingMount(replay_.disk.c_str(), kCacheDir,
                             std::string(Fstype()).c_str(), 0, nullptr),
                IsOk());
    EXPECT_THAT(CountInCache("SELECT count(*) FROM dirty"),
                absl_testing::IsOkAndHolds(Ge(1)));
    ASSERT_THAT(StartDcfs(), IsOk());
    // The start makes the attributes of a dirty inode unknown and reads them
    // again before it serves a request.
    ASSERT_OK_AND_ASSIGN(int64_t dirty, CountInCache(kDirtyInodes));
    EXPECT_THAT(
        CountInCache(absl::StrCat(kDirtyInodes, " AND attrs_valid >= 1")),
        absl_testing::IsOkAndHolds(dirty));
    ASSERT_THAT(DropCaches(kSrc), IsOk());
    EXPECT_THAT(CompareTrees(kMnt, kSrc), IsOk());
    EXPECT_THAT(mount_->Unmount(), IsOk());
    mount_.reset();
    EXPECT_THAT(BackingUmount2(kCacheDir, 0), IsOk());
  }

  std::optional<QuietWriteback> quiet_;
  Judge::Replay replay_;
  // The changes of the snapshot that ReplayEpoch compares.
  std::string changes_;
  absl_nullable std::unique_ptr<DmDevice> logged_;
  absl_nullable std::unique_ptr<DaemonMount> mount_;
  DaemonCounters daemon_;
  // The WAL's since its restart.
  std::string salt_;
  std::vector<OperationRecord> operations_;
  std::string strace_;
  // The database's file, which has no commit since the WAL's restart.
  std::string database_;
  ReferenceStates reference_;
  std::vector<WalSync> syncs_;
  // The last commit that each operation made durable.
  std::vector<int64_t> synced_;
  std::string listing_;
  std::vector<LogEntry> log_;
  uint64_t block_sectors_ = 0;
  uint64_t cut_ = 0;
  std::vector<uint64_t> flushes_;
  std::vector<Judge> judges_;
  std::vector<StateResult> results_;
};

TEST_F(SqliteDurabilityTest, EveryCrashStateIsOneThatTheModelAllows) {
  std::vector<Step> steps = kShortScript ? ShortScript() : FullScript();
  ASSERT_NO_FATAL_FAILURE(RunScript(steps));
  CheckDurability(steps);
  ASSERT_NO_FATAL_FAILURE(MakeReference());
  ASSERT_NO_FATAL_FAILURE(MatchFsyncs());
  ASSERT_NO_FATAL_FAILURE(CheckOracle());
  ASSERT_THAT(ReadLog(), IsOk());
  ASSERT_NO_FATAL_FAILURE(JudgeEpochs());
  CheckWhatWasReached();
  RestartOverTheLog();
}

}  // namespace
}  // namespace dcfs
