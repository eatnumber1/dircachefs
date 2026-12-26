// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whose cache a start over an NFS export may take (dcfs/migrate.h, Migrate). An
// export's root says nothing of the filesystem under it: with fsid= in the
// export's options its handle holds that number alone
// (fs/nfsd/nfsfh.c:_fh_update, Linux v6.12 and v6.18), so the roots of two
// disks exported with fsid=0 are equal; and the disks may be twins, filled
// alike. The starts that ask this are the library's, as in main.cc: the daemon
// refuses a soft mount, and here a request to a server that is away must fail.
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/magic.h>
#include <linux/stat.h>
#include <sys/statfs.h>

#include <cerrno>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/backing.h"
#include "dcfs/clone_source.h"
#include "dcfs/context.h"
#include "dcfs/device_id.h"
#include "dcfs/file_handle.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/nfs_client.h"
#include "dcfs/sqlite.h"
#include "dcfs/testonly/seeded_bitgen.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/nfs_server.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::AllOf;
using ::testing::AnyOf;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;

// The two disks' mount points in the image: the test's own disk, which
// EnterDebian mounts, and the second.
constexpr std::string_view kThisDisk = kSrc;
constexpr std::string_view kOtherDisk = "/other";
constexpr std::string_view kBootId = "one boot";

// An object as the client mount has it.
struct ClientObject {
  FileHandle handle = {};
  struct statx stx = {};
  absl::Time ctime;
};

absl::StatusOr<ClientObject> ObjectAt(std::string_view path) {
  ClientObject object;
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   BackingOpenat(DirFd::kCwd, path, O_PATH | O_NOFOLLOW));
  ASSIGN_OR_RETURN(object.handle, FileHandle::FromFd(fd));
  ASSIGN_OR_RETURN(object.stx,
                   BackingStatx(fd, "", AT_EMPTY_PATH, STATX_BASIC_STATS));
  std::optional<StatxTimeSet> times = StatxTimes(object.stx);
  if (!times.has_value()) {
    return InternalErrorBuilder() << path << " has no valid times";
  }
  object.ctime = times->ctime;
  return object;
}

// An inode's number and generation: on btrfs, the number of the transaction
// that made it (fs/btrfs/inode.c:btrfs_create_new_inode, Linux v6.18).
struct InodeNumbers {
  uint64_t ino = 0;
  int64_t generation = 0;

  friend bool operator==(const InodeNumbers &, const InodeNumbers &) = default;
};

absl::StatusOr<InodeNumbers> MakeFile(const std::string &path) {
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      BackingOpenat(DirFd::kCwd, path, O_RDONLY | O_CREAT | O_EXCL, 0600));
  InodeNumbers numbers;
  ASSIGN_OR_RETURN(ClientObject made, ObjectAt(path));
  numbers.ino = made.stx.stx_ino;
  uint32_t generation = 0;
  RETURN_IF_ERROR(BackingIoctl<FS_IOC_GETVERSION>(fd, &generation).status());
  numbers.generation = generation;
  return numbers;
}

absl::Status Remove(const std::string &path) {
  return BackingUnlinkat(DirFd::kCwd, path, 0);
}

// Makes `count` more transactions of the btrfs at `disk`.
absl::Status Commit(const std::string &disk, int64_t count) {
  ASSIGN_OR_RETURN(FileDescriptor root,
                   BackingOpenat(DirFd::kCwd, disk, O_RDONLY | O_DIRECTORY));
  for (int64_t i = 0; i < count; ++i) {
    RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, disk, 0755, 0));
    RETURN_IF_ERROR(BackingSyncfs(root));
  }
  return absl::OkStatus();
}

// Makes the file `name` on each of two btrfs disks with equal numbers, as disks
// that were filled alike have. The disk that is behind is brought up, until
// they are equal: btrfs may commit a transaction by itself at any time. That
// they meet rests on Commit's change and syncfs being one transaction; were
// they two, this would go on until the guest's time limit fails the test.
absl::Status MakeAlike(const std::string &one, const std::string &other,
                       std::string_view name) {
  std::string on_one = absl::StrCat(one, "/", name);
  std::string on_other = absl::StrCat(other, "/", name);
  while (true) {
    ASSIGN_OR_RETURN(InodeNumbers a, MakeFile(on_one));
    ASSIGN_OR_RETURN(InodeNumbers b, MakeFile(on_other));
    if (a == b) return absl::OkStatus();
    RETURN_IF_ERROR(Remove(on_one));
    RETURN_IF_ERROR(Remove(on_other));
    // btrfs hands out each number once, counting up.
    for (; a.ino < b.ino; ++a.ino) {
      RETURN_IF_ERROR(MakeFile(on_one).status());
      RETURN_IF_ERROR(Remove(on_one));
    }
    for (; b.ino < a.ino; ++b.ino) {
      RETURN_IF_ERROR(MakeFile(on_other).status());
      RETURN_IF_ERROR(Remove(on_other));
    }
    RETURN_IF_ERROR(Commit(one, b.generation - a.generation));
    RETURN_IF_ERROR(Commit(other, a.generation - b.generation));
  }
}

// Changes `later` until its change time is not that of `earlier`: two changes
// in one tick of the clock have the same.
absl::Status ChangeApart(const std::string &earlier, const std::string &later) {
  ASSIGN_OR_RETURN(ClientObject fixed, ObjectAt(earlier));
  while (true) {
    RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, later, 0755, 0));
    ASSIGN_OR_RETURN(ClientObject changed, ObjectAt(later));
    if (changed.ctime != fixed.ctime) return absl::OkStatus();
  }
}

class NfsSourceTest : public Cthon04Test {
 protected:
  // The client's, and the name of its file and of its cache.
  NfsClientVersion version_ = NfsClientVersion::kV3;
  std::string child_;

  // Exports `disk` with fsid=0, which is the root of an NFSv4 server's name
  // space too (exports(5)), and mounts it, soft unless `options` say otherwise:
  // a request to a server that is away fails.
  absl::Status Serve(std::string_view disk,
                     std::string_view options = "soft,timeo=1,retrans=1") {
    RETURN_IF_ERROR(InDebian({"/usr/sbin/exportfs", "-o",
                              "rw,fsid=0,no_subtree_check,no_root_squash",
                              absl::StrCat("127.0.0.1:", disk)}));
    return InDebian(Command("/bin/mount",
                            NfsMountArgs(version_,
                                         version_ == NfsClientVersion::kV3
                                             ? absl::StrCat("127.0.0.1:", disk)
                                             : "127.0.0.1:/",
                                         kNfs, options)));
  }
  static absl::Status Unserve(std::string_view disk) {
    RETURN_IF_ERROR(InDebian({"/bin/umount", std::string(kNfs)}));
    return InDebian(
        {"/usr/sbin/exportfs", "-u", absl::StrCat("127.0.0.1:", disk)});
  }

  static absl::Status StopThreads() {
    return InDebian({"/usr/sbin/rpc.nfsd", "0"});
  }

  // A start over the export that is mounted, on the cache of this version. With
  // `fill`, it then reads the attributes of the root and of kChild, as a mount
  // that serves them does. Every start is given another mount id, as SOURCE is
  // mounted again before each.
  // The server goes away before the start asks about an object, if `away`.
  absl::Status Start(bool fill = false, bool away = false) {
    ASSIGN_OR_RETURN(sqlite3::Connection db, OpenCache());
    MountFds mounts;
    absl::BitGen rng = SeededBitGen();
    Context ctx{.db = db, .mounts = mounts, .rng = rng};
    std::string source = Outside(kNfs);
    ASSIGN_OR_RETURN(
        FileDescriptor opened,
        BackingOpenat(DirFd::kCwd, source, O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    ASSIGN_OR_RETURN(SourceClones clones, CloneSourceToServe(opened));
    FileDescriptor root = std::move(clones.serving);
    mounts.SetNoAtime(std::move(clones.no_atime), clones.source_is_idmapped);
    ASSIGN_OR_RETURN(RootIdentity identity, ProbeRoot(ctx, root));
    EXPECT_EQ(identity.source.kind, SourceIdentity::Kind::kNfs);
    auto look_at =
        [&](const CachedObject &object) -> absl::StatusOr<ObjectNow> {
      if (away) RETURN_IF_ERROR(StopThreads());
      return LookAtObject(ctx, root, object);
    };
    ++mount_id_;
    RETURN_IF_ERROR(Migrate(db, identity,
                            {.boot_id = std::string(kBootId),
                             .mount_id = mount_id_,
                             .look_at = look_at}));
    RETURN_IF_ERROR(Startup(ctx, std::move(root), kBootId, mount_id_));
    if (!fill) return absl::OkStatus();
    RETURN_IF_ERROR(RefreshAttrs(ctx, kRootInode));
    ASSIGN_OR_RETURN(ClientObject child,
                     ObjectAt(absl::StrCat(source, "/", child_)));
    return UpsertInode(ctx, child.handle, child.stx, /*backing_gen=*/0)
        .status();
  }

  absl::StatusOr<std::unique_ptr<DcfsMount> absl_nonnull> StartTheDaemon()
      const {
    return DcfsMount::Start({.source = Outside(kNfs),
                             .mountpoint = Outside(kMnt),
                             .cache_db = DaemonCache()});
  }
  std::string DaemonCache() const {
    return absl::StrCat("/cache/daemon_", child_);
  }

  // The daemon serves only a mount with NFSv4.1 or later, hard (what else is in
  // RefuseMountOptions its unit test has), of a client that sends the ids of
  // users as numbers and takes no delegations of directories: Linux 7.3's does
  // until it is told not to. Without /sys, here under an empty file system, it
  // cannot know.
  void ExpectTheDaemonToServeOnlyWhatItCan() const {
    auto start = [this] { return StartTheDaemon().status(); };
    if (version_ == NfsClientVersion::kV3) {
      EXPECT_THAT(start(), StatusIs(testing::_, HasSubstr("with vers=3:")));
      return;
    }
    absl::StatusOr<std::string> delegations =
        ReadProcFile(kDirectoryDelegationsFile);
    ASSERT_THAT(BackingMount("tmpfs", "/sys", "tmpfs", 0, nullptr), IsOk());
    EXPECT_THAT(start(), StatusIs(testing::_, HasSubstr("mount sysfs")));
    ASSERT_THAT(BackingUmount2("/sys", 0), IsOk());
    bool takes_them = StatusToErrno(delegations.status()) != ENOENT;
    if (takes_them) {
      ASSERT_THAT(delegations, IsOkAndHolds("Y\n"));
      EXPECT_THAT(start(),
                  StatusIs(testing::_, HasSubstr("directory_delegations says "
                                                 "\"Y\", not N")));
      ASSERT_THAT(WriteStringToFile(kDirectoryDelegationsFile, "N"), IsOk());
    }
    ASSERT_THAT(ReadProcFile(kNumericIdsFile), IsOkAndHolds("Y\n"));
    ASSERT_THAT(WriteStringToFile(kNumericIdsFile, "N"), IsOk());
    EXPECT_THAT(start(), StatusIs(testing::_, HasSubstr("write Y")));
    ASSERT_THAT(WriteStringToFile(kNumericIdsFile, "Y"), IsOk());
    ExpectItToServe();
    ExpectADeadMountsFileToBeKept();
    // Last, as the client keeps what the server lets root do.
    ASSERT_THAT(InDebian({"/usr/sbin/exportfs", "-o",
                          "rw,fsid=0,no_subtree_check,root_squash",
                          absl::StrCat("127.0.0.1:", kThisDisk)}),
                IsOk());
    EXPECT_THAT(start(),
                StatusIs(testing::_, HasSubstr("with no_root_squash")));
    if (takes_them) {
      ASSERT_THAT(WriteStringToFile(kDirectoryDelegationsFile, *delegations),
                  IsOk());
    }
  }

  // A removed file that is open keeps its data, and its last close leaves
  // nothing on the server: the daemon has all that takes.
  void ExpectItToServe() const {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> mount, StartTheDaemon());
    ASSERT_THAT(Mkdir(absl::StrCat(Outside(kMnt), "/served")), IsOk());
    std::string removed = absl::StrCat(Outside(kMnt), "/served/removed");
    ASSERT_THAT(WriteStringToFile(removed, "data"), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor open,
                         BackingOpenat(DirFd::kCwd, removed, O_RDONLY));
    ASSERT_THAT(Remove(removed), IsOk());
    std::string on_server = absl::StrCat(Outside(kThisDisk), "/served");
    EXPECT_THAT(ListDirectory(on_server), IsOkAndHolds(SizeIs(1)));
    EXPECT_THAT(ReadAllFromBacking(open), IsOkAndHolds("data"));
    open = FileDescriptor();
    EXPECT_THAT(mount->Unmount(), IsOk());
    EXPECT_THAT(ListDirectory(on_server), IsOkAndHolds(IsEmpty()));
    ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, on_server, AT_REMOVEDIR), IsOk());
  }

  // A removed file that a program still has open through the mount of a killed
  // daemon keeps its data, also where the cache is deleted before the next
  // start: which connections may live is noted beside the cache too
  // (dcfs/hidden_name_notes.h). It goes from the server once the program is
  // done.
  void ExpectADeadMountsFileToBeKept() const {
    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> killed, StartTheDaemon());
    std::string directory = absl::StrCat(Outside(kMnt), "/dead");
    ASSERT_THAT(Mkdir(directory), IsOk());
    std::string removed = absl::StrCat(directory, "/removed");
    ASSERT_THAT(WriteStringToFile(removed, "data"), IsOk());
    ASSERT_OK_AND_ASSIGN(FileDescriptor open,
                         BackingOpenat(DirFd::kCwd, removed, O_RDONLY));
    ASSERT_THAT(Remove(removed), IsOk());
    ASSERT_THAT(killed->Crash(), IsOk());
    ASSERT_THAT(Remove(DaemonCache()), IsOk());
    for (std::string_view suffix : {"-wal", "-shm"}) {
      EXPECT_THAT(
          OkIfErrno(Remove(absl::StrCat(DaemonCache(), suffix)), ENOENT),
          IsOk());
    }

    ASSERT_OK_AND_ASSIGN(std::unique_ptr<DcfsMount> next, StartTheDaemon());
    std::string on_server = absl::StrCat(Outside(kThisDisk), "/dead");
    EXPECT_THAT(ListDirectory(directory), IsOkAndHolds(IsEmpty()));
    EXPECT_THAT(ListDirectory(on_server), IsOkAndHolds(SizeIs(1)));
    EXPECT_THAT(ReadAllFromBacking(open), IsOkAndHolds("data"));
    // The kernel asks the dead daemon to flush.
    EXPECT_THAT(open.Close(), StatusIs(absl::StatusCode::kFailedPrecondition));
    // The daemon looks at the connection with each request.
    EXPECT_THAT(ListDirectory(directory), IsOkAndHolds(IsEmpty()));
    EXPECT_THAT(next->Unmount(), IsOk());
    EXPECT_THAT(ListDirectory(on_server), IsOkAndHolds(IsEmpty()));
    ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, on_server, AT_REMOVEDIR), IsOk());
  }

  absl::StatusOr<sqlite3::Connection> OpenCache() const {
    return sqlite3::ConnectionFactory{.path = absl::StrCat("/cache/", child_)}
        .Open();
  }

  // As a change to the root leaves its row until its attributes are recorded.
  absl::Status MakeRootDirty() const {
    ASSIGN_OR_RETURN(sqlite3::Connection db, OpenCache());
    return db.Exec("INSERT INTO dirty (inode, seq) VALUES (1, 1)");
  }

 private:
  uint64_t mount_id_ = 0;
};

TEST_F(NfsSourceTest, ACacheOfAnotherExportOfTheSameFsidIsRefused) {
  ASSERT_THAT(EnterDebian(), IsOk());
  std::string this_disk = Outside(kThisDisk);
  std::string other_disk = Outside(kOtherDisk);
  ASSERT_THAT(Mkdir(other_disk), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor disk,
                       BackingOpenat(DirFd::kCwd, this_disk, O_RDONLY));
  ASSERT_OK_AND_ASSIGN(struct statfs stats, BackingFstatfs(disk));
  bool on_btrfs = std::cmp_equal(stats.f_type, BTRFS_SUPER_MAGIC);
  ASSERT_THAT(BackingMount("/dev/dcfs-scsi/sdb", other_disk,
                           on_btrfs ? "btrfs" : "ext4", 0, nullptr),
              IsOk());
  ASSERT_THAT(StartServer(NfsVersion::kV3AndV4), IsOk());

  struct Version {
    NfsClientVersion version;
    std::string_view name;
  };
  for (const Version &tried :
       {Version{.version = NfsClientVersion::kV3, .name = "v3"},
        Version{.version = NfsClientVersion::kV42, .name = "v4.2"}}) {
    SCOPED_TRACE(tried.name);
    version_ = tried.version;
    child_ = tried.name;
    std::string here = absl::StrCat(this_disk, "/", child_);
    std::string there = absl::StrCat(other_disk, "/", child_);
    if (on_btrfs) {
      ASSERT_THAT(MakeAlike(this_disk, other_disk, child_), IsOk());
    } else {
      ASSERT_THAT(MakeFile(here), IsOk());
      ASSERT_THAT(MakeFile(there), IsOk());
    }
    ASSERT_THAT(ChangeApart(here, there), IsOk());
    ASSERT_THAT(ChangeApart(this_disk, other_disk), IsOk());

    ASSERT_THAT(Serve(kThisDisk, "hard"), IsOk());
    ExpectTheDaemonToServeOnlyWhatItCan();
    ASSERT_THAT(Unserve(kThisDisk), IsOk());

    ASSERT_THAT(Serve(kThisDisk), IsOk());
    std::string mount = Outside(kNfs);
    std::string child = absl::StrCat(mount, "/", child_);
    ASSERT_OK_AND_ASSIGN(ClientObject this_root, ObjectAt(mount));
    ASSERT_OK_AND_ASSIGN(ClientObject this_child, ObjectAt(child));
    ASSERT_THAT(Start(/*fill=*/true), IsOk());
    ASSERT_THAT(Unserve(kThisDisk), IsOk());

    // The same export, mounted again: its root is as it was.
    ASSERT_THAT(Serve(kThisDisk), IsOk());
    EXPECT_THAT(Start(), IsOk());
    ASSERT_THAT(Unserve(kThisDisk), IsOk());

    ASSERT_THAT(Serve(kOtherDisk), IsOk());
    ASSERT_OK_AND_ASSIGN(ClientObject other_root, ObjectAt(mount));
    ASSERT_OK_AND_ASSIGN(ClientObject other_child, ObjectAt(child));
    // Nothing but its times tells the other export's root from this one's,
    EXPECT_EQ(other_root.handle, this_root.handle);
    EXPECT_EQ(other_root.stx.stx_ino, this_root.stx.stx_ino);
    EXPECT_NE(other_root.ctime, this_root.ctime);
    // and on btrfs nothing else tells the children apart either.
    if (on_btrfs) EXPECT_EQ(other_child.handle, this_child.handle);
    EXPECT_NE(other_child.ctime, this_child.ctime);
    // The birth time of the root, which NFSv4 gives from Linux 6.17 on, may
    // have told them apart already.
    EXPECT_THAT(Start(),
                StatusIs(absl::StatusCode::kFailedPrecondition,
                         AnyOf(HasSubstr("another NFS server or export"),
                               AllOf(HasSubstr("a different source directory"),
                                     Not(HasSubstr("birth time unknown"))))));
    ASSERT_THAT(Unserve(kOtherDisk), IsOk());

    // Its own export, after a crash that cut a change to the root before its
    // attributes were recorded: the child is the proof. A server that goes
    // away is not called another, though open_by_handle_at answers ESTALE as
    // it does for a file that is not there.
    ASSERT_THAT(MakeRootDirty(), IsOk());
    ASSERT_THAT(Mkdir(absl::StrCat(this_disk, "/change_", child_)), IsOk());
    ASSERT_THAT(Serve(kThisDisk), IsOk());
    EXPECT_THAT(Start(/*fill=*/false, /*away=*/true),
                StatusIs(absl::StatusCode::kFailedPrecondition,
                         HasSubstr("says nothing of the 1 objects")));
    ASSERT_THAT(StartNfsdThreads(NfsVersion::kV3AndV4), IsOk());
    EXPECT_THAT(Start(), IsOk());
    ASSERT_THAT(Unserve(kThisDisk), IsOk());

    ASSERT_OK_AND_ASSIGN(sqlite3::Connection db, OpenCache());
    ASSERT_OK_AND_ASSIGN(
        sqlite3::Statement * rows,
        db.Prepared("SELECT count(*) FROM inodes WHERE id > 1"));
    ASSERT_THAT(rows->Step(), IsOkAndHolds(true));
    EXPECT_EQ(rows->Column<int64_t>(0), 1);
  }
}

}  // namespace
}  // namespace dcfs
