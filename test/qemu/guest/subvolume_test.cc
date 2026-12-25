// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// btrfs subvolumes below SOURCE through dcfs (the clone-of-source plan,
// docs/plan/notes/clone-of-source-plan-2026-12-15.md, section 3; slices S5a
// to S5d). A subvolume is a stub directory, listed and stat'ed and refused
// inside, whose identity is derived from it (nodeid 2^63 + its tree id, a
// generation from its uuid; dcfs/subvolume.h): the same after a restart or a
// wiped database, and its handle decodes from its tree id alone. Each case
// runs cold (a new database, nothing listed) and warm (the tree listed
// through dcfs, dcfs unmounted cleanly and started again over the database),
// with names of its own.
#include "dcfs/subvolume.h"

#include <asm-generic/errno.h>

#include "dcfs/ioctl_requests.h"  // IWYU pragma: keep
// include-cleaner attributes the CLOCK_ ids to this header, not <ctime>.
#include <bits/time.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/span_of.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/ioctl_named_requests.h"  // IWYU pragma: keep
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;
using ::testing::Key;
using ::testing::Not;

// include/linux/exportfs.h:fid_type, which is not UAPI: FUSE's handle of a
// nodeid and a generation, in three 32-bit words
// (fs/fuse/inode.c:fuse_encode_fh, Linux v6.18).
constexpr int kFileidIno64Gen = 0x81;
constexpr uint32_t kFuseHandleBytes = 12;
// The handle's size is at most MAX_HANDLE_SZ (name_to_handle_at(2)).
constexpr uint32_t kMaxHandleBytes = 128;

// A file handle of at most kMaxHandleBytes bytes.
struct Handle {
  Handle() { get().handle_bytes = kMaxHandleBytes; }
  file_handle &get() { return *reinterpret_cast<file_handle *>(&buf.front()); }
  const file_handle &get() const {
    return *reinterpret_cast<const file_handle *>(&buf.front());
  }
  alignas(file_handle)
      std::array<unsigned char, sizeof(file_handle) + kMaxHandleBytes> buf = {};
};

// A FUSE handle of `identity` built by hand, as a client may build one: its
// nodeid in two words, then its generation (fs/fuse/inode.c:fuse_encode_fh).
Handle FuseHandle(const SubvolumeIdentity &identity) {
  Handle handle;
  handle.get().handle_bytes = kFuseHandleBytes;
  handle.get().handle_type = kFileidIno64Gen;
  std::array<uint32_t, kFuseHandleBytes / sizeof(uint32_t)> words = {
      static_cast<uint32_t>(identity.nodeid >> (CHAR_BIT * sizeof(uint32_t))),
      static_cast<uint32_t>(identity.nodeid), identity.generation};
  std::ranges::copy(
      std::bit_cast<std::array<unsigned char, sizeof(words)>>(words),
      std::span(handle.buf).subspan(offsetof(file_handle, f_handle)).begin());
  return handle;
}

absl::StatusOr<Handle> HandleOf(std::string_view path) {
  Handle handle;
  int mount_id = 0;
  RETURN_IF_ERROR(
      BackingNameToHandleAt(DirFd::Cwd(), path, handle.get(), mount_id));
  return handle;
}

// The nodeid and generation FUSE's handle of `path` (on a dcfs mount)
// carries: fh[0] the nodeid's high word, fh[1] its low word, fh[2] the
// generation.
absl::StatusOr<SubvolumeIdentity> FuseIdentityOf(std::string_view path) {
  ASSIGN_OR_RETURN(Handle handle, HandleOf(path));
  if (handle.get().handle_type != kFileidIno64Gen ||
      handle.get().handle_bytes != kFuseHandleBytes) {
    return absl::InternalError(absl::StrCat(
        path, ": handle type ", handle.get().handle_type, " of ",
        handle.get().handle_bytes, " bytes, not FUSE's nodeid and generation"));
  }
  std::array<unsigned char, kFuseHandleBytes> raw = {};
  std::ranges::copy(
      std::span(handle.buf)
          .subspan(offsetof(file_handle, f_handle), kFuseHandleBytes),
      raw.begin());
  auto words =
      std::bit_cast<std::array<uint32_t, kFuseHandleBytes / sizeof(uint32_t)>>(
          raw);
  return SubvolumeIdentity{
      .nodeid =
          (uint64_t{words[0]} << (CHAR_BIT * sizeof(uint32_t))) | words[1],
      .generation = words[2]};
}

// BTRFS_IOC_GET_SUBVOL_INFO of `path` on the backing: what the identity dcfs
// shows is derived from.
absl::StatusOr<btrfs_ioctl_get_subvol_info_args> InfoOf(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::Cwd(), path, O_RDONLY));
  btrfs_ioctl_get_subvol_info_args info = {};
  RETURN_IF_ERROR(BackingIoctl<BTRFS_IOC_GET_SUBVOL_INFO>(fd, &info).status());
  return info;
}

// The identity the design gives the subvolume at `path` on the backing.
absl::StatusOr<SubvolumeIdentity> DerivedIdentityOf(std::string_view path) {
  ASSIGN_OR_RETURN(btrfs_ioctl_get_subvol_info_args info, InfoOf(path));
  return SubvolumeIdentity{
      .nodeid = kSubvolumeNodeidBase + info.treeid,
      .generation = SubvolumeGeneration(std::to_array(info.uuid))};
}

// Copies `name` into an ioctl's fixed name field, keeping its last byte the
// NUL that ends it (the names here are a few bytes long).
template <typename Args>
void SetName(Args &args, std::string_view name) {
  name.copy(args.name, sizeof(args.name) - 1);
}

// An empty subvolume `name` in the directory `dir`
// (fs/btrfs/ioctl.c:btrfs_ioctl_snap_create, create_subvol).
absl::Status MakeSubvolume(std::string_view dir, std::string_view name) {
  btrfs_ioctl_vol_args args = {};
  SetName(args, name);
  ASSIGN_OR_RETURN(FileDescriptor at,
                   BackingOpenat(DirFd::Cwd(), dir, O_RDONLY | O_DIRECTORY));
  return BackingIoctl<BTRFS_IOC_SUBVOL_CREATE>(at, &args).status();
}

// Deletes the subvolume `name` in the directory `dir`
// (fs/btrfs/ioctl.c:btrfs_ioctl_snap_destroy).
absl::Status DeleteSubvolume(std::string_view dir, std::string_view name) {
  btrfs_ioctl_vol_args args = {};
  SetName(args, name);
  ASSIGN_OR_RETURN(FileDescriptor at,
                   BackingOpenat(DirFd::Cwd(), dir, O_RDONLY | O_DIRECTORY));
  return BackingIoctl<BTRFS_IOC_SNAP_DESTROY>(at, &args).status();
}

// A writable snapshot `name` in `dir` of the subvolume at `source`
// (fs/btrfs/ioctl.c:btrfs_ioctl_snap_create_v2).
absl::Status MakeSnapshot(std::string_view source, std::string_view dir,
                          std::string_view name) {
  btrfs_ioctl_vol_args_v2 args = {};
  SetName(args, name);
  ASSIGN_OR_RETURN(FileDescriptor from,
                   BackingOpenat(DirFd::Cwd(), source, O_RDONLY | O_DIRECTORY));
  ASSIGN_OR_RETURN(FileDescriptor at,
                   BackingOpenat(DirFd::Cwd(), dir, O_RDONLY | O_DIRECTORY));
  return BackingIoctl<BTRFS_IOC_SNAP_CREATE_V2>(at,
                                                {.args = args, .named = from})
      .status();
}

// Adds the name and inode of each record of `records` (what getdents64(2)
// wrote), except "." and "..": an error if a record is cut short or its
// length is wrong.
absl::Status AddInos(std::span<const char> records,
                     absl::flat_hash_map<std::string, uint64_t> &inos) {
  constexpr size_t kInoAt = offsetof(syscalls::linux_dirent64, d_ino);
  constexpr size_t kReclenAt = offsetof(syscalls::linux_dirent64, d_reclen);
  constexpr size_t kNameAt = offsetof(syscalls::linux_dirent64, d_name);
  while (!records.empty()) {
    size_t reclen = records.size() > kNameAt
                        ? Load<uint16_t>(records.subspan(kReclenAt))
                        : 0;
    if (reclen <= kNameAt || reclen > records.size()) {
      return absl::InternalError("a getdents64 record of a wrong length");
    }
    std::span<const char> field = records.subspan(kNameAt, reclen - kNameAt);
    std::string_view name(field.begin(), std::ranges::find(field, '\0'));
    if (name != "." && name != "..") {
      inos[name] = Load<uint64_t>(records.subspan(kInoAt));
    }
    records = records.subspan(reclen);
  }
  return absl::OkStatus();
}

// Each name in the directory `path` with the d_ino getdents64(2) gives it.
absl::StatusOr<absl::flat_hash_map<std::string, uint64_t>> DirentInos(
    std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::Cwd(), path, O_RDONLY | O_DIRECTORY));
  absl::flat_hash_map<std::string, uint64_t> inos;
  // chosen: room for every entry these tests make in one call; the loop
  // reads to the end, so any size gives the same map.
  constexpr size_t kBufferBytes = 4096;
  std::vector<char> buf(kBufferBytes);
  while (true) {
    ASSIGN_OR_RETURN(ssize_t n, BackingGetdents64(fd, buf.data(), buf.size()));
    if (n == 0) return inos;
    RETURN_IF_ERROR(AddInos(
        std::span<const char>(buf).first(static_cast<size_t>(n)), inos));
  }
}

absl::StatusOr<struct stat> StatOf(std::string_view path) {
  return BackingFstatat(DirFd::Cwd(), path, AT_SYMLINK_NOFOLLOW);
}

int StatErrno(std::string_view path) {
  return StatusToErrno(StatOf(path).status());
}

// How many lines of `log` hold `text`.
int LinesWith(std::string_view log, std::string_view text) {
  return static_cast<int>(absl::c_count_if(
      absl::StrSplit(log, '\n'),
      [&](std::string_view line) { return absl::StrContains(line, text); }));
}

// The overflow uid and gid (include/linux/highuid.h:DEFAULT_OVERFLOWUID,
// Linux v6.18): an owner no test runs as.
constexpr uid_t kNobody = 65534;

enum class Start { kCold, kWarm };

// SOURCE is `src`, a writable snapshot of the subvolume `a`, which held the
// subvolumes `s1/n` and `s2/n`: so SOURCE is a subvolume itself, and holds
// their empty placeholders (B9 of the plan). In it, the file `f`, the
// directory `d` and the subvolume `sv`, with the file `inner` and mode 0705.
class SubvolumeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const ::testing::TestInfo *test =
        ::testing::UnitTest::GetInstance()->current_test_info();
    std::string name = absl::StrCat(test->test_suite_name(), "-", test->name());
    base_ = absl::StrCat(TestTmp(), "/", name);
    cached_ = absl::StrCat("/mnt/", name, ".cached");
    std::string cache_dir = absl::StrCat("/tmp/", name, "-cache");
    db_ = absl::StrCat(cache_dir, "/db");
    ASSERT_THAT(Mkdir(base_), IsOk());
    ASSERT_THAT(Mkdir(cached_), IsOk());
    ASSERT_THAT(Mkdir(cache_dir), IsOk());
    ASSERT_THAT(MakeSubvolume(base_, "a"), IsOk());
    for (std::string_view dir : {"a/s1", "a/s2"}) {
      ASSERT_THAT(Mkdir(InBase(dir)), IsOk());
      ASSERT_THAT(MakeSubvolume(InBase(dir), "n"), IsOk());
    }
    ASSERT_THAT(MakeSnapshot(InBase("a"), base_, "src"), IsOk());
    ASSERT_THAT(WriteFile(Src("f"), "data"), IsOk());
    ASSERT_THAT(Mkdir(Src("d")), IsOk());
    ASSERT_THAT(MakeSubvolume(Src(), "sv"), IsOk());
    ASSERT_THAT(WriteFile(Src("sv/inner"), "inner"), IsOk());
    ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Src("sv"), 0705, 0), IsOk());

    ASSERT_THAT(StartDaemon(), IsOk());
    if (start() == Start::kWarm) {
      ASSERT_THAT(ListDirectory(cached_), IsOk());
      ASSERT_THAT(StatOf(Cached("sv")), IsOk());
      ASSERT_THAT(Restart(), IsOk());
    }
  }

  void TearDown() override {
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
    RemoveAll(base_);
  }

  // How the case starts: cold or warm.
  virtual Start start() const = 0;

  // The cases, each run cold and warm (TEST_F below).
  void ListedAndStatedWithItsDerivedIdentity();
  void RefusedInside();
  void SameIdentityAfterRestart();
  void SameIdentityAfterCacheWipe();
  void HandleDecodesToTheStubAfterRestart();
  void ASnapshotsPlaceholderIsAStub();
  void TwoPlaceholdersAreTwoDirectories();
  void APlaceholdersHandleIsStaleAfterAWipe();
  void HandleSurvivesRestartAndWipe();
  void HandleOfDeletedSubvolumeIsStale();
  void HandleOfRecreatedNameIsStale();
  void HandleOutsideSourceIsRefused();
  void HandleOfASubvolumeMovedOutIsStale();
  void HandleOfANestedSubvolumeIsRefused();
  void HandleOfSourceItselfIsRefused();
  void AWriteInsideIsSeenOnTheStub();
  void ASubvolumeMadeAgainAtItsNameIsSeen();
  void ADeletedSubvolumeIsGoneAtTheNextStat();
  void AStatThroughADecodedHandleIsLive();
  void ASubvolumeMadeWhileRunningIsSeen();
  void ADeletedSubvolumeIsStaleThenUnlisted();
  void APlaceholderIsMadeAsTheBackingMakesIt();
  void AHeldPlaceholderKeepsItsInstance();

  std::string InBase(std::string_view rel) const {
    return absl::StrCat(base_, "/", rel);
  }
  std::string Src(std::string_view rel = "") const {
    return rel.empty() ? absl::StrCat(base_, "/src")
                       : absl::StrCat(base_, "/src/", rel);
  }
  std::string Cached(std::string_view rel) const {
    return absl::StrCat(cached_, "/", rel);
  }

  absl::Status StartDaemon() {
    // A counters file of its own for each daemon: a new daemon's counts
    // start at 0.
    counters_file_ = absl::StrCat(db_, "-counters-", ++starts_);
    RETURN_IF_ERROR(CountInto(counters_file_));
    ASSIGN_OR_RETURN(
        mount_, DcfsMount::Start(
                    {.source = Src(), .mountpoint = cached_, .cache_db = db_}));
    return absl::OkStatus();
  }

  // A clean unmount, then a start over the same database.
  absl::Status Restart() {
    RETURN_IF_ERROR(mount_->Unmount());
    mount_.reset();
    return StartDaemon();
  }

  // A clean unmount, the database deleted, then a start: a cold cache.
  absl::Status RestartWiped() {
    RETURN_IF_ERROR(mount_->Unmount());
    mount_.reset();
    for (std::string_view suffix : {"", "-wal", "-shm"}) {
      absl::Status gone =
          BackingUnlinkat(DirFd::Cwd(), absl::StrCat(db_, suffix), 0);
      if (!gone.ok() && StatusToErrno(gone) != ENOENT) return gone;
    }
    return StartDaemon();
  }

  // open_by_handle_at(2) of `handle` on the dcfs mount, O_PATH: the decode
  // alone, no FUSE open of the stub (which is refused).
  absl::StatusOr<FileDescriptor> OpenByHandle(const Handle &handle) const {
    ASSIGN_OR_RETURN(
        FileDescriptor mount,
        BackingOpenat(DirFd::Cwd(), cached_, O_RDONLY | O_DIRECTORY));
    return BackingOpenByHandleAt(mount, handle.get(), O_PATH);
  }
  int OpenByHandleErrno(const Handle &handle) const {
    return StatusToErrno(OpenByHandle(handle).status());
  }

  // The running daemon's counters (test/qemu/guest/daemon_costs.h).
  absl::StatusOr<DaemonCounters> counters() const {
    ASSIGN_OR_RETURN(pid_t pid, mount_->Running());
    return DaemonCounters{
        .counters = counters_file_, .mount = cached_, .pid = pid};
  }

  std::string base_;
  std::string cached_;
  std::string db_;
  std::string counters_file_;
  int starts_ = 0;  // daemons started so far
  std::unique_ptr<DcfsMount> mount_;
};

// readdir lists `sv` with d_ino 2^63 + its tree id; stat gives a directory
// of that st_ino, with the subvolume root's mode, owner and times; its FUSE
// generation is the hash of its uuid. Ordinary names keep their backing
// numbers.
void SubvolumeTest::ListedAndStatedWithItsDerivedIdentity() {
  ASSERT_OK_AND_ASSIGN(SubvolumeIdentity want, DerivedIdentityOf(Src("sv")));
  ASSERT_OK_AND_ASSIGN(struct stat root, StatOf(Src("sv")));
  ASSERT_OK_AND_ASSIGN(struct stat file, StatOf(Src("f")));
  ASSERT_OK_AND_ASSIGN(struct stat dir, StatOf(Src("d")));

  ASSERT_OK_AND_ASSIGN(auto inos, DirentInos(cached_));
  EXPECT_THAT(inos, Contains(std::pair<const std::string, uint64_t>(
                        "sv", want.nodeid)));
  EXPECT_THAT(
      inos, Contains(std::pair<const std::string, uint64_t>("f", file.st_ino)));
  EXPECT_THAT(
      inos, Contains(std::pair<const std::string, uint64_t>("d", dir.st_ino)));

  ASSERT_OK_AND_ASSIGN(struct stat stub, StatOf(Cached("sv")));
  EXPECT_TRUE(S_ISDIR(stub.st_mode));
  EXPECT_EQ(stub.st_ino, want.nodeid);
  EXPECT_EQ(stub.st_mode, root.st_mode);
  EXPECT_EQ(stub.st_uid, root.st_uid);
  EXPECT_EQ(stub.st_gid, root.st_gid);
  EXPECT_EQ(stub.st_mtim.tv_sec, root.st_mtim.tv_sec);
  EXPECT_EQ(stub.st_mtim.tv_nsec, root.st_mtim.tv_nsec);
  EXPECT_EQ(stub.st_ctim.tv_sec, root.st_ctim.tv_sec);
  EXPECT_EQ(stub.st_ctim.tv_nsec, root.st_ctim.tv_nsec);
  ASSERT_OK_AND_ASSIGN(struct stat served_file, StatOf(Cached("f")));
  EXPECT_EQ(served_file.st_ino, file.st_ino);

  EXPECT_NE(want.generation, 0U);
  EXPECT_THAT(FuseIdentityOf(Cached("sv")), IsOkAndHolds(want));
}

// Anything inside `sv` is ENOTSUP, a rename or link into it too (the kernel
// looks the target name up in it first); renaming it is EXDEV, removing it
// EBUSY, changing it ENOTSUP. Nothing reached the backing. The listing
// that met it logged one ERROR (cold; warm, the listing came from the
// cache), and the refusals one per subvolume in this run. These were
// boundary.sh's and create.sh's subvolume checks.
void SubvolumeTest::RefusedInside() {
  EXPECT_EQ(StatusToErrno(ListDirectory(Cached("sv")).status()), ENOTSUP);
  EXPECT_EQ(StatErrno(Cached("sv/inner")), ENOTSUP);
  EXPECT_EQ(StatusToErrno(BackingOpenat(DirFd::Cwd(), Cached("sv/new"),
                                        O_CREAT | O_EXCL | O_WRONLY, 0644)
                              .status()),
            ENOTSUP);
  EXPECT_EQ(
      StatusToErrno(BackingMkdirat(DirFd::Cwd(), Cached("sv/newdir"), 0755)),
      ENOTSUP);
  EXPECT_EQ(StatusToErrno(BackingLinkat(DirFd::Cwd(), Cached("f"), DirFd::Cwd(),
                                        Cached("sv/f"), 0)),
            ENOTSUP);
  EXPECT_EQ(StatusToErrno(BackingRenameat2(DirFd::Cwd(), Cached("f"),
                                           DirFd::Cwd(), Cached("sv/f"), 0)),
            ENOTSUP);
  EXPECT_EQ(StatusToErrno(BackingRenameat2(DirFd::Cwd(), Cached("sv"),
                                           DirFd::Cwd(), Cached("moved"), 0)),
            EXDEV);
  EXPECT_EQ(
      StatusToErrno(BackingUnlinkat(DirFd::Cwd(), Cached("sv"), AT_REMOVEDIR)),
      EBUSY);
  EXPECT_EQ(StatusToErrno(BackingFchmodat(DirFd::Cwd(), Cached("sv"), 0700, 0)),
            ENOTSUP);

  for (std::string_view gone : {"sv/new", "sv/newdir", "sv/f", "moved"}) {
    EXPECT_EQ(StatErrno(Src(gone)), ENOENT) << gone;
  }
  EXPECT_THAT(StatOf(Src("f")), IsOk());
  EXPECT_THAT(StatOf(Src("sv/inner")), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat root, StatOf(Src("sv")));
  EXPECT_EQ(root.st_mode & kModeBits, 0705U);

  ASSERT_OK_AND_ASSIGN(std::string log, mount_->Log());
  // Not shown at the default level, cold or warm (dcfs.v=1 shows it).
  EXPECT_EQ(LinesWith(log, "boundary sv under inode "), 0) << log;
  EXPECT_EQ(LinesWith(log, "the boundary stub sv "), 1) << log;
}

// The nodeid and generation are the same after a clean restart over the
// same database.
void SubvolumeTest::SameIdentityAfterRestart() {
  ASSERT_OK_AND_ASSIGN(SubvolumeIdentity before, FuseIdentityOf(Cached("sv")));
  ASSERT_THAT(Restart(), IsOk());
  EXPECT_THAT(FuseIdentityOf(Cached("sv")), IsOkAndHolds(before));
  ASSERT_OK_AND_ASSIGN(struct stat stub, StatOf(Cached("sv")));
  EXPECT_EQ(stub.st_ino, before.nodeid);
}

// ... and after the database is deleted between the runs, which a stub's
// stored nodeid and random generation could not give.
void SubvolumeTest::SameIdentityAfterCacheWipe() {
  ASSERT_OK_AND_ASSIGN(SubvolumeIdentity before, FuseIdentityOf(Cached("sv")));
  ASSERT_THAT(RestartWiped(), IsOk());
  EXPECT_THAT(FuseIdentityOf(Cached("sv")), IsOkAndHolds(before));
  ASSERT_OK_AND_ASSIGN(struct stat stub, StatOf(Cached("sv")));
  EXPECT_EQ(stub.st_ino, before.nodeid);
}

// A handle of `sv` taken before a restart decodes after it, in a kernel that
// holds no inode for it: the decode is LOOKUP(nodeid, "."), which answers
// the stub, and the open is then refused like any other (EOPNOTSUPP, not
// ESTALE). This was boundary.sh's handle-boundary-stub-decodes.
void SubvolumeTest::HandleDecodesToTheStubAfterRestart() {
  ASSERT_OK_AND_ASSIGN(Handle handle, HandleOf(Cached("sv")));
  ASSERT_THAT(Restart(), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor mount,
      BackingOpenat(DirFd::Cwd(), cached_, O_RDONLY | O_DIRECTORY));
  EXPECT_EQ(StatusToErrno(
                BackingOpenByHandleAt(mount, handle.get(), O_RDONLY).status()),
            EOPNOTSUPP);
}

// The snapshot's placeholder of `s1/n` (an empty directory, inode 2 on the
// superblock's device) is no subvolume to identify: a stub with a nodeid of
// its own from kPlaceholderNodeidBase up (dcfs/subvolume.h, Placeholder),
// listed and stat'ed, and refused inside, rather than a listing that fails.
void SubvolumeTest::ASnapshotsPlaceholderIsAStub() {
  ASSERT_OK_AND_ASSIGN(struct stat native, StatOf(Src("s1/n")));
  ASSERT_EQ(native.st_ino, 2U) << "not the placeholder";
  ASSERT_OK_AND_ASSIGN(struct stat stub, StatOf(Cached("s1/n")));
  EXPECT_TRUE(S_ISDIR(stub.st_mode));
  EXPECT_GE(stub.st_ino, kPlaceholderNodeidBase);
  EXPECT_EQ(stub.st_mode, native.st_mode);
  ASSERT_OK_AND_ASSIGN(auto inos, DirentInos(Cached("s1")));
  EXPECT_THAT(
      inos, Contains(std::pair<const std::string, uint64_t>("n", stub.st_ino)));
  ASSERT_OK_AND_ASSIGN(SubvolumeIdentity fuse, FuseIdentityOf(Cached("s1/n")));
  EXPECT_EQ(fuse.nodeid, stub.st_ino);
  EXPECT_NE(fuse.generation, 0U);
  EXPECT_EQ(
      StatusToErrno(BackingMkdirat(DirFd::Cwd(), Cached("s1/n/newdir"), 0755)),
      ENOTSUP);
}

// Two placeholders are two directories to the kernel: their nodeids differ,
// so looking one up never moves the other's dentry (fs/dcache.c:
// d_splice_alias_ops, __d_unalias, Linux v6.18, move a directory's one
// alias to wherever its inode is found again). With one nodeid for both, a
// stat of s2/n moved the working directory s1/n to s2/n.
void SubvolumeTest::TwoPlaceholdersAreTwoDirectories() {
  ASSERT_THAT(syscalls::chdir(Cached("s1/n")), IsOk());
  absl::Cleanup back = [] { EXPECT_THAT(syscalls::chdir("/"), IsOk()); };
  ASSERT_OK_AND_ASSIGN(struct stat second, StatOf(Cached("s2/n")));
  ASSERT_OK_AND_ASSIGN(std::string cwd, syscalls::getcwd());
  EXPECT_TRUE(absl::EndsWith(cwd, "/s1/n")) << cwd;
  ASSERT_OK_AND_ASSIGN(struct stat first, StatOf(Cached("s1/n")));
  EXPECT_NE(first.st_ino, second.st_ino);
  EXPECT_GE(first.st_ino, kPlaceholderNodeidBase);
  EXPECT_GE(second.st_ino, kPlaceholderNodeidBase);
}

// A placeholder's handle taken before the cache is wiped is stale after
// it, even when its nodeid is handed out again to the other placeholder:
// the generation is drawn anew (fs/fuse/inode.c:fuse_get_dentry compares
// it; formal/known_bugs/ident_placeholder_fixed_generation).
void SubvolumeTest::APlaceholdersHandleIsStaleAfterAWipe() {
  ASSERT_OK_AND_ASSIGN(Handle handle, HandleOf(Cached("s1/n")));
  ASSERT_OK_AND_ASSIGN(SubvolumeIdentity before,
                       FuseIdentityOf(Cached("s1/n")));
  ASSERT_THAT(RestartWiped(), IsOk());
  // s2/n first: the counter hands it s1/n's old nodeid.
  ASSERT_OK_AND_ASSIGN(SubvolumeIdentity other, FuseIdentityOf(Cached("s2/n")));
  EXPECT_EQ(other.nodeid, before.nodeid);
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor mount,
      BackingOpenat(DirFd::Cwd(), cached_, O_RDONLY | O_DIRECTORY));
  EXPECT_EQ(StatusToErrno(
                BackingOpenByHandleAt(mount, handle.get(), O_RDONLY).status()),
            ESTALE);
}

// A handle of `sv` taken before opens after a restart and after the
// database is wiped, each a new mount whose kernel holds no inode of it: the
// decode is LOOKUP(nodeid, "."), and the directory's reconnection
// LOOKUP(nodeid, ".."), both answered from the tree id alone after the wipe
// (fs/fuse/inode.c:fuse_get_dentry, fuse_get_parent; fs/exportfs/expfs.c:
// reconnect_path). It reaches the same subvolume.
void SubvolumeTest::HandleSurvivesRestartAndWipe() {
  ASSERT_OK_AND_ASSIGN(SubvolumeIdentity want, DerivedIdentityOf(Src("sv")));
  ASSERT_OK_AND_ASSIGN(Handle handle, HandleOf(Cached("sv")));
  for (bool wipe : {false, true}) {
    SCOPED_TRACE(wipe ? "after a wipe" : "after a restart");
    ASSERT_THAT(wipe ? RestartWiped() : Restart(), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor fd, OpenByHandle(handle));
    ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(fd));
    EXPECT_EQ(st.st_ino, want.nodeid);
    EXPECT_TRUE(S_ISDIR(st.st_mode));
    EXPECT_THAT(FuseIdentityOf(Cached("sv")), IsOkAndHolds(want));
  }
}

// After `sv` is deleted in the host, its old handle is ESTALE: with the
// kernel's caches dropped, so it holds no inode of it, and after a restart.
// The row the warm start keeps for `sv` does not answer it (B7: the btrfs
// handle of a deleted subvolume is ESTALE).
void SubvolumeTest::HandleOfDeletedSubvolumeIsStale() {
  ASSERT_OK_AND_ASSIGN(Handle handle, HandleOf(Cached("sv")));
  ASSERT_THAT(DeleteSubvolume(Src(), "sv"), IsOk());
  ASSERT_THAT(DropCaches(Src()), IsOk());
  EXPECT_EQ(OpenByHandleErrno(handle), ESTALE);
  ASSERT_THAT(Restart(), IsOk());
  EXPECT_EQ(OpenByHandleErrno(handle), ESTALE);
}

// `sv` deleted and made again gets a new tree id (B6): the old handle is
// ESTALE, and once dcfs reads the name again (a wiped database: dcfs never
// lists again a directory it holds complete) it has the new identity.
void SubvolumeTest::HandleOfRecreatedNameIsStale() {
  ASSERT_OK_AND_ASSIGN(SubvolumeIdentity old, DerivedIdentityOf(Src("sv")));
  ASSERT_OK_AND_ASSIGN(Handle handle, HandleOf(Cached("sv")));
  ASSERT_THAT(DeleteSubvolume(Src(), "sv"), IsOk());
  ASSERT_THAT(MakeSubvolume(Src(), "sv"), IsOk());
  ASSERT_OK_AND_ASSIGN(SubvolumeIdentity now, DerivedIdentityOf(Src("sv")));
  ASSERT_NE(now.nodeid, old.nodeid);
  ASSERT_THAT(DropCaches(Src()), IsOk());
  EXPECT_EQ(OpenByHandleErrno(handle), ESTALE);
  ASSERT_THAT(RestartWiped(), IsOk());
  EXPECT_EQ(OpenByHandleErrno(handle), ESTALE);
  EXPECT_THAT(FuseIdentityOf(Cached("sv")), IsOkAndHolds(now));
}

// A subvolume beside SOURCE is no stub of this dcfs: a FUSE handle built for
// it, with the generation its uuid gives, is ESTALE (formal/ident.tla,
// OnlySourceDecoded). This is the outcome end to end: the kernel's reconnect
// of a directory its parent does not list refuses it too
// (fs/exportfs/expfs.c:reconnect_one), so dcfs's own below-SOURCE check is
// tested in dcfs/backing_boundary_test.cc, and here by the moved subvolume.
void SubvolumeTest::HandleOutsideSourceIsRefused() {
  ASSERT_THAT(MakeSubvolume(base_, "out"), IsOk());
  ASSERT_OK_AND_ASSIGN(SubvolumeIdentity out, DerivedIdentityOf(InBase("out")));
  EXPECT_EQ(OpenByHandleErrno(FuseHandle(out)), ESTALE);
}

// `sv` moved out of SOURCE in the host (a subvolume's root may change trees,
// fs/btrfs/inode.c:btrfs_rename) leaves the listing dcfs cached naming it,
// so the kernel's reconnect would find it there: only dcfs's below-SOURCE
// check makes the old handle ESTALE (formal/known_bugs/
// ident_decode_outside_source).
void SubvolumeTest::HandleOfASubvolumeMovedOutIsStale() {
  ASSERT_OK_AND_ASSIGN(Handle handle, HandleOf(Cached("sv")));
  ASSERT_THAT(BackingRenameat2(DirFd::Cwd(), Src("sv"), DirFd::Cwd(),
                               InBase("moved"), 0),
              IsOk());
  ASSERT_THAT(DropCaches(Src()), IsOk());
  EXPECT_EQ(OpenByHandleErrno(handle), ESTALE);
}

// A subvolume nested in `sv` is inside a stub, which dcfs does not serve: its
// handle is ESTALE too, though every directory above it is below SOURCE.
// End to end, as HandleOutsideSourceIsRefused: the kernel's reconnect would
// refuse it too; dcfs's own check is backing_boundary_test's
// ASubvolumeNestedInAnotherIsStale (ident_decode_crosses_subvols).
void SubvolumeTest::HandleOfANestedSubvolumeIsRefused() {
  ASSERT_THAT(MakeSubvolume(Src("sv"), "nested"), IsOk());
  ASSERT_OK_AND_ASSIGN(SubvolumeIdentity nested,
                       DerivedIdentityOf(Src("sv/nested")));
  EXPECT_EQ(OpenByHandleErrno(FuseHandle(nested)), ESTALE);
}

// SOURCE here is a subvolume itself, served as the root (nodeid 1): a handle
// built for its tree id is ESTALE, not a second nodeid for the root. End to
// end: the kernel's reconnect refuses it too (the root lists no entry of
// that nodeid; fs/exportfs/expfs.c:reconnect_one); dcfs's own check is
// backing_boundary_test's SourceIsASubvolumeTest
// (ident_decode_own_subvolume).
void SubvolumeTest::HandleOfSourceItselfIsRefused() {
  ASSERT_OK_AND_ASSIGN(SubvolumeIdentity source, DerivedIdentityOf(Src()));
  EXPECT_EQ(OpenByHandleErrno(FuseHandle(source)), ESTALE);
}

// A file written inside `sv` on the backing, which never passes through
// dcfs, changes the subvolume root's size, mtime and ctime: the next stat
// of the stub shows them (formal/subvol_pins.tla, AttrsLive).
void SubvolumeTest::AWriteInsideIsSeenOnTheStub() {
  ASSERT_OK_AND_ASSIGN(struct stat before, StatOf(Cached("sv")));
  ASSERT_THAT(WriteFile(Src("sv/written"), "x"), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat root, StatOf(Src("sv")));
  // btrfs counts a directory's size in its names' bytes, twice
  // (fs/btrfs/inode.c:btrfs_add_link, Linux v6.18).
  ASSERT_NE(root.st_size, before.st_size) << "the write changed no size";
  ASSERT_OK_AND_ASSIGN(struct stat stub, StatOf(Cached("sv")));
  EXPECT_EQ(stub.st_size, root.st_size);
  EXPECT_EQ(stub.st_mtim.tv_sec, root.st_mtim.tv_sec);
  EXPECT_EQ(stub.st_mtim.tv_nsec, root.st_mtim.tv_nsec);
  EXPECT_EQ(stub.st_ctim.tv_sec, root.st_ctim.tv_sec);
  EXPECT_EQ(stub.st_ctim.tv_nsec, root.st_ctim.tv_nsec);
}

// `sv` deleted and made again (a new tree id) while dcfs is stopped: the
// stub dcfs recorded for the name is not what it holds any more, so the
// first stat finds it out (PinBoundary: ESTALE, the name marked
// unknown, the kernel's LOOKUP_REVAL retry) and shows the new subvolume.
void SubvolumeTest::ASubvolumeMadeAgainAtItsNameIsSeen() {
  ASSERT_OK_AND_ASSIGN(SubvolumeIdentity before, FuseIdentityOf(Cached("sv")));
  ASSERT_THAT(mount_->Unmount(), IsOk());
  mount_.reset();
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor src,
      BackingOpenat(DirFd::Cwd(), Src(), O_RDONLY | O_DIRECTORY));
  btrfs_ioctl_vol_args args = {};
  SetName(args, "sv");
  ASSERT_THAT(BackingIoctl<BTRFS_IOC_SNAP_DESTROY>(src, &args), IsOk());
  ASSERT_THAT(MakeSubvolume(Src(), "sv"), IsOk());
  ASSERT_OK_AND_ASSIGN(SubvolumeIdentity want, DerivedIdentityOf(Src("sv")));
  ASSERT_NE(want.nodeid, before.nodeid);
  ASSERT_THAT(StartDaemon(), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat stub, StatOf(Cached("sv")));
  EXPECT_EQ(stub.st_ino, want.nodeid);
  EXPECT_THAT(FuseIdentityOf(Cached("sv")), IsOkAndHolds(want));
}

// The descriptors the daemon has open in the subvolume of device number `dev`
// (each has its own), once it has released every handle (WaitForReleases: a
// close's RELEASE reaches it in the background). Not all it has open: a
// background thread's file may come or go between two counts.
absl::StatusOr<size_t> DaemonFdsIn(dev_t dev, const DcfsMount &mount,
                                   const DaemonCounters &counters) {
  RETURN_IF_ERROR(WaitForReleases(counters));
  ASSIGN_OR_RETURN(pid_t pid, mount.Running());
  std::string directory = absl::StrCat("/proc/", pid, "/fd");
  ASSIGN_OR_RETURN(std::vector<std::string> fds, ListDirectory(directory));
  size_t count = 0;
  for (const std::string &fd : fds) {
    // stat(2) follows the link to what the descriptor is open on.
    absl::StatusOr<struct stat> st =
        syscalls::stat(absl::StrCat(directory, "/", fd));
    if (absl::IsNotFound(st.status())) continue;  // closed since the listing
    RETURN_IF_ERROR(st.status());
    if (st->st_dev == dev) ++count;
  }
  return count;
}

// `sv`, its root pinned by a stat through dcfs, deleted on the backing: the
// next stat through dcfs answers as the backing does (ENOENT), and the pin
// is released (russ, 2026-12-15: "Check on each stat, accept residue";
// formal/subvol_pins.tla, DeadNotServed). The pin outlives the kernel's
// nodeid (russ, 2026-12-16: "Pin for dcfs's lifetime"; PinsKept), so a pin
// the daemon took before this case (the warm start's listing and stat)
// may already be held when it begins.
void SubvolumeTest::ADeletedSubvolumeIsGoneAtTheNextStat() {
  ASSERT_THAT(StatOf(Cached("sv")), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat root, StatOf(Src("sv")));
  ASSERT_OK_AND_ASSIGN(DaemonCounters before, counters());
  ASSERT_THAT(DaemonFdsIn(root.st_dev, *mount_, before), IsOkAndHolds(1))
      << "the pin";
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor src,
      BackingOpenat(DirFd::Cwd(), Src(), O_RDONLY | O_DIRECTORY));
  btrfs_ioctl_vol_args args = {};
  SetName(args, "sv");
  ASSERT_THAT(BackingIoctl<BTRFS_IOC_SNAP_DESTROY>(src, &args), IsOk());
  ASSERT_EQ(StatErrno(Src("sv")), ENOENT);

  EXPECT_EQ(StatErrno(Cached("sv")), ENOENT);
  ASSERT_OK_AND_ASSIGN(DaemonCounters after, counters());
  EXPECT_THAT(DaemonFdsIn(root.st_dev, *mount_, after), IsOkAndHolds(0))
      << "the pin stays";
}

// A handle of `sv` decoded after the database is wiped, then a write
// inside `sv` on the backing: a stat through the decoded descriptor shows
// the new size and times. A guard: the kernel reconnects a decoded
// directory (fs/exportfs/expfs.c:exportfs_decode_fh_raw, reconnect_path,
// Linux v6.18) and, FUSE having no get_name, lists the parent for its name
// (fs/exportfs/expfs.c:get_name) by a READDIRPLUS at offset 0
// (fs/fuse/readdir.c:fuse_use_readdirplus), which records the row, pins
// the root and sets the inode's attribute timeout to 0.
void SubvolumeTest::AStatThroughADecodedHandleIsLive() {
  ASSERT_OK_AND_ASSIGN(Handle handle, HandleOf(Cached("sv")));
  ASSERT_THAT(RestartWiped(), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor fd, OpenByHandle(handle));
  ASSERT_OK_AND_ASSIGN(struct stat before, BackingFstat(fd));
  ASSERT_THAT(WriteFile(Src("sv/written"), "x"), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat root, StatOf(Src("sv")));
  ASSERT_NE(root.st_size, before.st_size) << "the write changed no size";
  ASSERT_OK_AND_ASSIGN(struct stat after, BackingFstat(fd));
  EXPECT_EQ(after.st_size, root.st_size);
  EXPECT_EQ(after.st_mtim.tv_sec, root.st_mtim.tv_sec);
  EXPECT_EQ(after.st_mtim.tv_nsec, root.st_mtim.tv_nsec);
}

// A subvolume made in the host while dcfs runs, in `d`, whose names dcfs has
// not read: a lookup of its name probes it and shows a stub with the
// identity derived from the new tree id, which the listing of `d` gives too
// (formal/ident.tla, OobCreate).
void SubvolumeTest::ASubvolumeMadeWhileRunningIsSeen() {
  ASSERT_THAT(StatOf(Cached("d")), IsOk());
  ASSERT_THAT(MakeSubvolume(Src("d"), "made"), IsOk());
  ASSERT_OK_AND_ASSIGN(SubvolumeIdentity want,
                       DerivedIdentityOf(Src("d/made")));
  ASSERT_OK_AND_ASSIGN(struct stat stub, StatOf(Cached("d/made")));
  EXPECT_TRUE(S_ISDIR(stub.st_mode));
  EXPECT_EQ(stub.st_ino, want.nodeid);
  EXPECT_THAT(FuseIdentityOf(Cached("d/made")), IsOkAndHolds(want));
  ASSERT_OK_AND_ASSIGN(auto inos, DirentInos(Cached("d")));
  EXPECT_THAT(inos, Contains(std::pair<const std::string, uint64_t>(
                        "made", want.nodeid)));
}

// `sv`, held open through dcfs (O_PATH) and listed, deleted in the host:
// a stat of its nodeid is ESTALE, not the attributes the held root would
// still give (B7; formal/subvol_pins.tla, DeadNotServed), and the name then
// resolves as absent, and the parent's listing no longer holds it
// (formal/ident.tla, OobUnlink).
void SubvolumeTest::ADeletedSubvolumeIsStaleThenUnlisted() {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor held,
      BackingOpenat(DirFd::Cwd(), Cached("sv"), O_PATH | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(auto before, DirentInos(cached_));
  ASSERT_TRUE(before.contains("sv"));
  ASSERT_THAT(DeleteSubvolume(Src(), "sv"), IsOk());
  EXPECT_EQ(StatusToErrno(BackingFstat(held).status()), ESTALE);
  // ADeletedSubvolumeIsGoneAtTheNextStat tests this answer; here it is the
  // walk that finds the name gone before the listing.
  ASSERT_EQ(StatErrno(Cached("sv")), ENOENT);
  ASSERT_OK_AND_ASSIGN(auto after, DirentInos(cached_));
  EXPECT_FALSE(after.contains("sv"));
}

// A placeholder through dcfs is made as btrfs makes one at each lookup
// (kernel_facts_btrfs_subvol_test's APlaceholderIsMadeAnewAtEachInstantiation;
// DirCacheFS::PlaceholderAttr): after its parent's owner and atime change
// through dcfs, a stat shows every field the backing's stat shows, ctime and
// mtime one time no earlier than the stat, and it reaches no backing call.
void SubvolumeTest::APlaceholderIsMadeAsTheBackingMakesIt() {
  ASSERT_OK_AND_ASSIGN(struct stat first, StatOf(Cached("s1/n")));
  ASSERT_NE(first.st_uid, kNobody);
  ASSERT_THAT(BackingFchownat(DirFd::Cwd(), Cached("s1"), kNobody, kNobody,
                              AT_SYMLINK_NOFOLLOW),
              IsOk());
  // chosen: an atime no clock gives now.
  constexpr struct timespec kAtime = {.tv_sec = 1000000000, .tv_nsec = 7};
  std::array<struct timespec, 2> times = {kAtime,
                                          {.tv_sec = 0, .tv_nsec = UTIME_OMIT}};
  ASSERT_THAT(BackingUtimensat(DirFd::Cwd(), Cached("s1"), times.data(),
                               AT_SYMLINK_NOFOLLOW),
              IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat native, StatOf(Src("s1/n")));
  ASSERT_EQ(native.st_uid, kNobody) << "the backing kept its old placeholder";

  ASSERT_OK_AND_ASSIGN(DaemonCounters daemon, counters());
  ASSERT_OK_AND_ASSIGN(Costs costs, CostsOf(daemon, [&] {
                         return StatOf(Cached("s1/n")).status();
                       }));
  EXPECT_THAT(costs, Not(Contains(Key(kBackingCalls)))) << "a disk read";
  // The clock of files' times, which dcfs's own are of (dcfs/file_clock.h).
  ASSERT_OK_AND_ASSIGN(struct timespec start,
                       syscalls::clock_gettime(CLOCK_REALTIME_COARSE));
  ASSERT_OK_AND_ASSIGN(struct stat served, StatOf(Cached("s1/n")));
  EXPECT_EQ(served.st_ino, first.st_ino);
  EXPECT_EQ(served.st_mode, native.st_mode);
  EXPECT_EQ(served.st_nlink, native.st_nlink);
  EXPECT_EQ(served.st_uid, native.st_uid);
  EXPECT_EQ(served.st_gid, native.st_gid);
  EXPECT_EQ(served.st_rdev, native.st_rdev);
  EXPECT_EQ(served.st_size, native.st_size);
  EXPECT_EQ(served.st_blocks, native.st_blocks);
  EXPECT_EQ(served.st_blksize, native.st_blksize);
  EXPECT_EQ(served.st_atim.tv_sec, native.st_atim.tv_sec);
  EXPECT_EQ(served.st_atim.tv_nsec, native.st_atim.tv_nsec);
  EXPECT_EQ(served.st_mtim.tv_sec, served.st_ctim.tv_sec);
  EXPECT_EQ(served.st_mtim.tv_nsec, served.st_ctim.tv_nsec);
  EXPECT_GE(std::pair(served.st_ctim.tv_sec, served.st_ctim.tv_nsec),
            std::pair(start.tv_sec, start.tv_nsec));
  // No birth time, as the backing's statx reports none
  // (APlaceholderIsMadeAnewAtEachInstantiation).
  ASSERT_OK_AND_ASSIGN(struct statx with_btime,
                       BackingStatx(DirFd::Cwd(), Cached("s1/n"),
                                    AT_SYMLINK_NOFOLLOW, STATX_BTIME));
  EXPECT_EQ(with_btime.stx_mask & STATX_BTIME, 0U);
}

// A placeholder held open through dcfs keeps the instance it was made as,
// as one held on the backing does (kernel_facts_btrfs_subvol_test's
// AHeldPlaceholderIsNotMadeAnew): after its parent's owner changes, the
// held descriptor's fstat gives the owner and times it had.
void SubvolumeTest::AHeldPlaceholderKeepsItsInstance() {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor held,
      BackingOpenat(DirFd::Cwd(), Cached("s1/n"), O_PATH | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor native_held,
      BackingOpenat(DirFd::Cwd(), Src("s1/n"), O_PATH | O_DIRECTORY));
  ASSERT_OK_AND_ASSIGN(struct stat before, BackingFstat(held));
  ASSERT_NE(before.st_uid, kNobody);
  ASSERT_THAT(BackingFchownat(DirFd::Cwd(), Cached("s1"), kNobody, kNobody,
                              AT_SYMLINK_NOFOLLOW),
              IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat native, BackingFstat(native_held));
  ASSERT_OK_AND_ASSIGN(struct stat after, BackingFstat(held));
  EXPECT_EQ(after.st_uid, native.st_uid);
  EXPECT_EQ(after.st_gid, native.st_gid);
  EXPECT_EQ(after.st_uid, before.st_uid);
  EXPECT_EQ(after.st_ctim.tv_sec, before.st_ctim.tv_sec);
  EXPECT_EQ(after.st_ctim.tv_nsec, before.st_ctim.tv_nsec);
  EXPECT_EQ(after.st_mtim.tv_sec, before.st_mtim.tv_sec);
  EXPECT_EQ(after.st_mtim.tv_nsec, before.st_mtim.tv_nsec);
}

class ColdSubvolumeTest : public SubvolumeTest {
 protected:
  Start start() const override { return Start::kCold; }
};

class WarmSubvolumeTest : public SubvolumeTest {
 protected:
  Start start() const override { return Start::kWarm; }
};

TEST_F(ColdSubvolumeTest, ListedAndStatedWithItsDerivedIdentity) {
  ListedAndStatedWithItsDerivedIdentity();
}
TEST_F(WarmSubvolumeTest, ListedAndStatedWithItsDerivedIdentity) {
  ListedAndStatedWithItsDerivedIdentity();
}
TEST_F(ColdSubvolumeTest, RefusedInside) { RefusedInside(); }
TEST_F(WarmSubvolumeTest, RefusedInside) { RefusedInside(); }
TEST_F(ColdSubvolumeTest, SameIdentityAfterRestart) {
  SameIdentityAfterRestart();
}
TEST_F(WarmSubvolumeTest, SameIdentityAfterRestart) {
  SameIdentityAfterRestart();
}
TEST_F(ColdSubvolumeTest, SameIdentityAfterCacheWipe) {
  SameIdentityAfterCacheWipe();
}
TEST_F(WarmSubvolumeTest, SameIdentityAfterCacheWipe) {
  SameIdentityAfterCacheWipe();
}
TEST_F(ColdSubvolumeTest, HandleDecodesToTheStubAfterRestart) {
  HandleDecodesToTheStubAfterRestart();
}
TEST_F(WarmSubvolumeTest, HandleDecodesToTheStubAfterRestart) {
  HandleDecodesToTheStubAfterRestart();
}
TEST_F(ColdSubvolumeTest, ASnapshotsPlaceholderIsAStub) {
  ASnapshotsPlaceholderIsAStub();
}
TEST_F(WarmSubvolumeTest, ASnapshotsPlaceholderIsAStub) {
  ASnapshotsPlaceholderIsAStub();
}
TEST_F(ColdSubvolumeTest, TwoPlaceholdersAreTwoDirectories) {
  TwoPlaceholdersAreTwoDirectories();
}
TEST_F(WarmSubvolumeTest, TwoPlaceholdersAreTwoDirectories) {
  TwoPlaceholdersAreTwoDirectories();
}

TEST_F(ColdSubvolumeTest, APlaceholdersHandleIsStaleAfterAWipe) {
  APlaceholdersHandleIsStaleAfterAWipe();
}
TEST_F(WarmSubvolumeTest, APlaceholdersHandleIsStaleAfterAWipe) {
  APlaceholdersHandleIsStaleAfterAWipe();
}
TEST_F(ColdSubvolumeTest, HandleSurvivesRestartAndWipe) {
  HandleSurvivesRestartAndWipe();
}
TEST_F(WarmSubvolumeTest, HandleSurvivesRestartAndWipe) {
  HandleSurvivesRestartAndWipe();
}
TEST_F(ColdSubvolumeTest, HandleOfDeletedSubvolumeIsStale) {
  HandleOfDeletedSubvolumeIsStale();
}
TEST_F(WarmSubvolumeTest, HandleOfDeletedSubvolumeIsStale) {
  HandleOfDeletedSubvolumeIsStale();
}
TEST_F(ColdSubvolumeTest, HandleOfRecreatedNameIsStale) {
  HandleOfRecreatedNameIsStale();
}
TEST_F(WarmSubvolumeTest, HandleOfRecreatedNameIsStale) {
  HandleOfRecreatedNameIsStale();
}
TEST_F(ColdSubvolumeTest, HandleOutsideSourceIsRefused) {
  HandleOutsideSourceIsRefused();
}
TEST_F(WarmSubvolumeTest, HandleOutsideSourceIsRefused) {
  HandleOutsideSourceIsRefused();
}
TEST_F(ColdSubvolumeTest, HandleOfASubvolumeMovedOutIsStale) {
  HandleOfASubvolumeMovedOutIsStale();
}
TEST_F(WarmSubvolumeTest, HandleOfASubvolumeMovedOutIsStale) {
  HandleOfASubvolumeMovedOutIsStale();
}
TEST_F(ColdSubvolumeTest, HandleOfANestedSubvolumeIsRefused) {
  HandleOfANestedSubvolumeIsRefused();
}
TEST_F(WarmSubvolumeTest, HandleOfANestedSubvolumeIsRefused) {
  HandleOfANestedSubvolumeIsRefused();
}
TEST_F(ColdSubvolumeTest, HandleOfSourceItselfIsRefused) {
  HandleOfSourceItselfIsRefused();
}
TEST_F(WarmSubvolumeTest, HandleOfSourceItselfIsRefused) {
  HandleOfSourceItselfIsRefused();
}

TEST_F(ColdSubvolumeTest, AWriteInsideIsSeenOnTheStub) {
  AWriteInsideIsSeenOnTheStub();
}
TEST_F(WarmSubvolumeTest, AWriteInsideIsSeenOnTheStub) {
  AWriteInsideIsSeenOnTheStub();
}
TEST_F(ColdSubvolumeTest, ASubvolumeMadeAgainAtItsNameIsSeen) {
  ASubvolumeMadeAgainAtItsNameIsSeen();
}
TEST_F(WarmSubvolumeTest, ASubvolumeMadeAgainAtItsNameIsSeen) {
  ASubvolumeMadeAgainAtItsNameIsSeen();
}
TEST_F(ColdSubvolumeTest, ADeletedSubvolumeIsGoneAtTheNextStat) {
  ADeletedSubvolumeIsGoneAtTheNextStat();
}
TEST_F(WarmSubvolumeTest, ADeletedSubvolumeIsGoneAtTheNextStat) {
  ADeletedSubvolumeIsGoneAtTheNextStat();
}
TEST_F(ColdSubvolumeTest, AStatThroughADecodedHandleIsLive) {
  AStatThroughADecodedHandleIsLive();
}
TEST_F(WarmSubvolumeTest, AStatThroughADecodedHandleIsLive) {
  AStatThroughADecodedHandleIsLive();
}
TEST_F(ColdSubvolumeTest, ASubvolumeMadeWhileRunningIsSeen) {
  ASubvolumeMadeWhileRunningIsSeen();
}
TEST_F(WarmSubvolumeTest, ASubvolumeMadeWhileRunningIsSeen) {
  ASubvolumeMadeWhileRunningIsSeen();
}
TEST_F(ColdSubvolumeTest, APlaceholderIsMadeAsTheBackingMakesIt) {
  APlaceholderIsMadeAsTheBackingMakesIt();
}
TEST_F(WarmSubvolumeTest, APlaceholderIsMadeAsTheBackingMakesIt) {
  APlaceholderIsMadeAsTheBackingMakesIt();
}
TEST_F(ColdSubvolumeTest, AHeldPlaceholderKeepsItsInstance) {
  AHeldPlaceholderKeepsItsInstance();
}
TEST_F(WarmSubvolumeTest, AHeldPlaceholderKeepsItsInstance) {
  AHeldPlaceholderKeepsItsInstance();
}
TEST_F(ColdSubvolumeTest, ADeletedSubvolumeIsStaleThenUnlisted) {
  ADeletedSubvolumeIsStaleThenUnlisted();
}
TEST_F(WarmSubvolumeTest, ADeletedSubvolumeIsStaleThenUnlisted) {
  ADeletedSubvolumeIsStaleThenUnlisted();
}

}  // namespace
}  // namespace dcfs
