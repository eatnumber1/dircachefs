// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// dcfs exported over real NFSv4 by the guest's own nfsd, and mounted over the
// loopback: what a client sees of it, what it costs the disk, and what a
// restart of the daemon below the export does to the client. The other tests
// of file handles have no server between them and dcfs.
#include <fcntl.h>
#include <linux/magic.h>
// include-cleaner looks for SIGTERM in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <signal.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* and MNT_* macros)
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/types.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <future>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/ret_check.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/deployment_checks.h"
#include "test/qemu/guest/disk_requests.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_facts_nfs.h"
#include "test/qemu/guest/kernel_log.h"
#include "test/qemu/guest/kernel_oops.h"
#include "test/qemu/guest/nfs_server.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr std::string_view kAName = "/a.txt";
constexpr std::string_view kAContents = "what the held handle names";
constexpr std::string_view kBigName = "/content.bin";
// More than the client reads ahead, so that a read of the rest after a restart
// asks the server.
constexpr std::string_view kBigBytes = "4194304";
constexpr size_t kFirstPart = size_t{64} << 10;
constexpr int kSmallFiles = 20;

// <linux/syslog.h>'s SYSLOG_ACTION_CLEAR, which is no part of the UAPI.
constexpr int kSyslogActionClear = 5;

constexpr std::string_view kBind = "/export-bind";
constexpr std::string_view kNfsOfBind = "/nfs-bind";
// An export of a directory of the disk itself, for what nfsd does there.
constexpr std::string_view kNative = "/export-native";
constexpr std::string_view kNfsOfNative = "/nfs-native";

// chosen: any uid but root's, which owns every file here.
constexpr uid_t kAnother = 1000;

// "<path> <inode> <mode> <links> <owner> <group> <size>" of `root` and of each
// object below it but what is in or below "d", which holds the subvolume of
// ASubvolumeIsAStub: a stub through dcfs and a directory in the source.
absl::StatusOr<std::vector<std::string>> Listing(std::string_view root) {
  std::vector<std::string> lines;
  std::vector<std::string> pending = {""};
  while (!pending.empty()) {
    std::string below = std::move(pending.back());
    pending.pop_back();
    std::string path = absl::StrCat(root, below);
    ASSIGN_OR_RETURN(struct stat st,
                     BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
    lines.push_back(absl::StrCat(below, " ", st.st_ino, " ", st.st_mode, " ",
                                 st.st_nlink, " ", st.st_uid, " ", st.st_gid,
                                 " ", st.st_size));
    if (!S_ISDIR(st.st_mode)) continue;
    ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(path));
    for (const std::string &name : names) {
      if (below.empty() && name == "d") continue;
      pending.push_back(absl::StrCat(below, "/", name));
    }
  }
  std::ranges::sort(lines);
  return lines;
}

// What `make`, a change of the file at `path`, gets as `kAnother`:
// "<what> <errno> size <size>".
absl::StatusOr<std::string> ChangeByAnother(
    std::string_view what, const std::string &path,
    absl::FunctionRef<absl::Status()> make) {
  absl::Status made = std::async(std::launch::async, [make]() -> absl::Status {
                        RETURN_IF_ERROR(syscalls::setfsuid(kAnother));
                        return make();
                      }).get();
  ASSIGN_OR_RETURN(struct stat st, BackingFstatat(DirFd::kCwd, path));
  return absl::StrCat(what, " ", StatusToErrno(made), " size ", st.st_size);
}

// What `kAnother` gets of each change of a new file at `path`, which anyone may
// write, and which of its times have moved after one is set to now.
absl::StatusOr<std::vector<std::string>> ChangesByAnother(
    const std::string &path) {
  constexpr off_t kShorter = 3;
  constexpr mode_t kAnyone = 0666;
  constexpr time_t kLongAgo = 100000;
  constexpr struct timespec kBefore[] = {{.tv_sec = kLongAgo, .tv_nsec = 0},
                                         {.tv_sec = kLongAgo, .tv_nsec = 0}};
  constexpr struct timespec kModified[] = {{.tv_sec = 0, .tv_nsec = UTIME_OMIT},
                                           {.tv_sec = 0, .tv_nsec = UTIME_NOW}};
  RETURN_IF_ERROR(WriteFile(path, kAContents));
  RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, path, kAnyone, 0));
  ASSIGN_OR_RETURN(std::string truncated,
                   ChangeByAnother("truncate", path, [&path] {
                     return BackingTruncate(path, kShorter);
                   }));
  ASSIGN_OR_RETURN(
      std::string opened, ChangeByAnother("O_TRUNC", path, [&path] {
        return BackingOpenat(DirFd::kCwd, path, O_WRONLY | O_TRUNC).status();
      }));
  RETURN_IF_ERROR(BackingUtimensat(DirFd::kCwd, path, kBefore, 0));
  ASSIGN_OR_RETURN(std::string set, ChangeByAnother("mtime", path, [&] {
                     return BackingUtimensat(DirFd::kCwd, path, kModified, 0);
                   }));
  ASSIGN_OR_RETURN(struct stat st, BackingFstatat(DirFd::kCwd, path));
  auto moved = [](const struct timespec &time) -> std::string_view {
    return time.tv_sec > kLongAgo ? "moved" : "left";
  };
  return std::vector<std::string>{
      std::move(truncated), std::move(opened), std::move(set),
      absl::StrCat("mtime ", moved(st.st_mtim), ", atime ", moved(st.st_atim))};
}

// nfsd asks again for what each export's path is: it holds the mount that was
// there, and every request through it, those of a file held open too, fails
// with EIO until its entry expires.
absl::Status FlushExports() { return InDebian({"/usr/sbin/exportfs", "-f"}); }

class NfsTest : public testing::Test {
 protected:
  // One server for the whole binary.
  static void SetUpTestSuite() {
    absl::StatusOr<std::unique_ptr<NfsStack>> stack = NfsStack::Start();
    ASSERT_THAT(stack, IsOk());
    Stack() = *std::move(stack);
  }
  static void TearDownTestSuite() { Stack().reset(); }

  static std::unique_ptr<NfsStack> absl_nullable &Stack() {
    static absl::NoDestructor<std::unique_ptr<NfsStack>> stack;
    return *stack;
  }

  void SetUp() override {
    ASSERT_NE(Stack(), nullptr);
    case_ = testing::UnitTest::GetInstance()->current_test_info()->name();
    source_ = absl::StrCat(TestTmp(), "/", case_);
    db_ = absl::StrCat("/cache/", case_, ".db");
    export_ = absl::StrCat(kMnt, "/", case_);
    ASSERT_OK_AND_ASSIGN(std::string mounts, ReadProcFile("/proc/self/mounts"));
    ASSERT_OK_AND_ASSIGN(disk_, DiskMountedAt(mounts, TestTmp()));
    ASSERT_THAT(MakeSource(), IsOk());
    ASSERT_THAT(Mkdir(Outside(export_)), IsOk());
    ASSERT_THAT(StartDaemon(), IsOk());
    // The server refuses to go below a mount without crossmnt.
    ASSERT_THAT(Export(export_, "crossmnt,"), IsOk());
    ASSERT_THAT(MountNfs(export_, kNfs), IsOk());
  }

  void TearDown() override {
    if (HasFailure() && mount_ != nullptr) {
      absl::StatusOr<std::string> log = mount_->Log();
      LOG(INFO) << "dcfs's output: "
                << (log.ok() ? *log : absl::StrCat(log.status()));
    }
    EXPECT_THAT(InDebian({"/bin/umount", "-f", std::string(kNfs)}), IsOk());
    EXPECT_THAT(Unexport(export_), IsOk());
    // nfsd holds files of the mount after the unexport.
    EXPECT_THAT(Stack()->StopNfsdThreads(), IsOk());
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
    EXPECT_THAT(Stack()->StartNfsdThreads(), IsOk());
  }

  absl::Status MakeSource() const {
    RETURN_IF_ERROR(Mkdir(source_));
    RETURN_IF_ERROR(Mkdir(absl::StrCat(source_, "/d")));
    RETURN_IF_ERROR(Mkdir(absl::StrCat(source_, "/d1")));
    RETURN_IF_ERROR(Mkdir(absl::StrCat(source_, "/d1/d2")));
    for (int i = 0; i < kSmallFiles; ++i) {
      RETURN_IF_ERROR(WriteFile(
          absl::StrCat(source_, i % 2 == 0 ? "" : "/d1", "/file_", i, ".txt"),
          absl::StrCat("tree content ", i)));
    }
    RETURN_IF_ERROR(WriteFile(absl::StrCat(source_, kAName), kAContents));
    RETURN_IF_ERROR(RunCommand({"/test/data/testutil", "seedfile",
                                absl::StrCat(source_, kBigName),
                                std::string(kBigBytes), "4"}));
    return DropCaches(source_);
  }

  absl::Status StartDaemon() {
    ASSIGN_OR_RETURN(mount_, StartDcfsMount({.source = source_,
                                             .mountpoint = Outside(export_),
                                             .cache_db = db_}));
    return absl::OkStatus();
  }

  // Ends the daemon and takes its mount, which it leaves, off: detached, since
  // nfsd holds it. The client and the server are not touched.
  absl::Status StopDaemon() {
    ASSIGN_OR_RETURN(pid_t pid, mount_->Running());
    RETURN_IF_ERROR(syscalls::kill(pid, SIGTERM));
    ASSIGN_OR_RETURN(int wait_status, mount_->Reap());
    RET_CHECK_EQ(wait_status, 0) << DescribeWaitStatus(wait_status);
    RETURN_IF_ERROR(BackingUmount2(Outside(export_), MNT_DETACH));
    mount_.reset();
    return absl::OkStatus();
  }

  static absl::Status Export(std::string_view path, std::string_view extra) {
    static int fsid = 0;
    return InDebian({"/usr/sbin/exportfs", "-o",
                     absl::StrCat("rw,fsid=", ++fsid, ",", extra,
                                  "no_subtree_check,no_root_squash"),
                     absl::StrCat("127.0.0.1:", path)});
  }

  static absl::Status Unexport(std::string_view path) {
    return InDebian(
        {"/usr/sbin/exportfs", "-u", absl::StrCat("127.0.0.1:", path)});
  }

  // NFSv4.0, whose client confirms its id again after a server's restart
  // (SETCLIENTID_CONFIRM), which AnOpenFileOutlivesAWipedCache counts.
  static absl::Status MountNfs(std::string_view path, std::string_view at) {
    return InDebian(
        Command("/bin/mount",
                NfsMountArgs(NfsClientVersion::kV40,
                             absl::StrCat("127.0.0.1:", path), at, "nolock")));
  }

  absl::StatusOr<uint64_t> DiskReads() const {
    ASSIGN_OR_RETURN(DiskRequests requests, RequestsOfQuietDisk(disk_, [] {
                       return ReadProcFile("/proc/diskstats");
                     }));
    return requests.reads;
  }

  static std::string OverNfs(std::string_view name) {
    return absl::StrCat(Outside(kNfs), name);
  }

  std::string case_;
  std::string source_;
  std::string db_;
  std::string export_;  // in the image
  std::string disk_;
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

TEST_F(NfsTest, AListingIsTheSources) {
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> source, Listing(source_));
  EXPECT_THAT(Listing(Outside(kNfs)), IsOkAndHolds(source));
}

TEST_F(NfsTest, AWarmListingReadsNoDisk) {
  ASSERT_THAT(Listing(Outside(kNfs)), IsOk());
  // The client's caches too: they are the same kernel's.
  ASSERT_THAT(DropCaches(source_), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t before, DiskReads());
  EXPECT_THAT(Listing(Outside(kNfs)), IsOk());
  EXPECT_THAT(DiskReads(), IsOkAndHolds(before));
}

TEST_F(NfsTest, ContentsComeFromTheDisk) {
  ASSERT_OK_AND_ASSIGN(std::string contents,
                       ReadFileToString(absl::StrCat(source_, kBigName)));
  ASSERT_THAT(DropCaches(source_), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t before, DiskReads());
  ASSERT_OK_AND_ASSIGN(std::string served, ReadFileToString(OverNfs(kBigName)));
  EXPECT_TRUE(served == contents);
  EXPECT_THAT(DiskReads(), IsOkAndHolds(Gt(before)));
}

// The kernel finds the nodeid of a handle it no longer holds with a LOOKUP of
// "." in it, which the next daemon answers from the cache database
// (docs/design.md, "Identity").
TEST_F(NfsTest, AHeldFileOutlivesARestart) {
  ASSERT_OK_AND_ASSIGN(std::string contents,
                       ReadFileToString(absl::StrCat(source_, kBigName)));
  ASSERT_THAT(DropCaches(source_), IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(DirFd::kCwd, OverNfs(kBigName), O_RDONLY));
  std::string first(kFirstPart, '\0');
  ASSERT_THAT(BackingRead(held, first.data(), first.size()),
              IsOkAndHolds(kFirstPart));
  EXPECT_TRUE(contents.starts_with(first));

  ASSERT_THAT(StopDaemon(), IsOk());
  ASSERT_THAT(StartDaemon(), IsOk());
  ASSERT_THAT(FlushExports(), IsOk());

  ASSERT_OK_AND_ASSIGN(uint64_t before, DiskReads());
  ASSERT_OK_AND_ASSIGN(std::string rest, ReadAllFromBacking(held));
  EXPECT_TRUE(absl::StrCat(first, rest) == contents);
  // Not from the client's cache.
  EXPECT_THAT(DiskReads(), IsOkAndHolds(Gt(before)));

  ASSERT_OK_AND_ASSIGN(std::vector<std::string> source, Listing(source_));
  EXPECT_THAT(Listing(Outside(kNfs)), IsOkAndHolds(source));
}

TEST_F(NfsTest, AWriteReachesTheSource) {
  constexpr std::string_view kWritten = "written over NFS";
  ASSERT_THAT(WriteFile(OverNfs("/written"), kWritten), IsOk());
  EXPECT_THAT(ReadFileToString(absl::StrCat(source_, "/written")),
              IsOkAndHolds(kWritten));
  EXPECT_THAT(ReadFileToString(OverNfs("/written")), IsOkAndHolds(kWritten));
}

// A client that may write a file and does not own it truncates it, and sets its
// mtime to now: nfsd asks the filesystem for the size and the mtime in one
// change, and for a time to now as no utimensat(2) does, so that neither needs
// the owner (fs/nfsd/vfs.c:__nfsd_setattr, fs/attr.c:setattr_prepare, Linux
// v6.18). Native and dcfs are one server's two exports. No proof: what dcfs
// does with such a request is proved (tools/parser_proof/proof_only/
// harness_setattr.cc and harness_attribute_change.cc), but that nfsd and the
// FUSE side send it, and what nfsd's client gets natively, is code of the
// kernel that no proof here runs (tools/kernel_proof has neither).
TEST_F(NfsTest, AWriterWhoIsNotTheOwnerChangesAFileAsNatively) {
  std::string native = Outside(kNative);
  std::string directory = absl::StrCat(source_, "-native");
  ASSERT_THAT(Mkdir(directory), IsOk());
  ASSERT_THAT(Mkdir(native), IsOk());
  ASSERT_THAT(Mkdir(Outside(kNfsOfNative)), IsOk());
  ASSERT_THAT(
      BackingMount(directory.c_str(), native, nullptr, MS_BIND, nullptr),
      IsOk());
  ASSERT_THAT(Export(kNative, ""), IsOk());
  ASSERT_THAT(MountNfs(kNative, kNfsOfNative), IsOk());

  EXPECT_THAT(
      ChangesByAnother(absl::StrCat(Outside(kNfsOfNative), "/shared")),
      IsOkAndHolds(ElementsAre("truncate 0 size 3", "O_TRUNC 0 size 0",
                               "mtime 0 size 0", "mtime moved, atime left")));
  EXPECT_THAT(
      ChangesByAnother(OverNfs("/shared")),
      IsOkAndHolds(ElementsAre("truncate 0 size 3", "O_TRUNC 0 size 0",
                               "mtime 0 size 0", "mtime moved, atime left")));

  EXPECT_THAT(InDebian({"/bin/umount", "-f", std::string(kNfsOfNative)}),
              IsOk());
  EXPECT_THAT(Unexport(kNative), IsOk());
  // nfsd holds files of it for some time after the unexport.
  EXPECT_THAT(BackingUmount2(native, MNT_DETACH), IsOk());
}

// An export of a bind mount of dcfs (README.md, "NFS"): the bind mount keeps
// the dead mount alive, so it must be taken off and made again too.
TEST_F(NfsTest, ABindMountIsExportedAgainAfterARestart) {
  std::string bind = Outside(kBind);
  std::string read = absl::StrCat(Outside(kNfsOfBind), kAName);
  auto bind_and_export = [&]() -> absl::Status {
    RETURN_IF_ERROR(BackingMount(Outside(export_).c_str(), bind, nullptr,
                                 MS_BIND, nullptr));
    return InDebian({"/usr/sbin/exportfs", "-o",
                     "rw,fsid=100,no_subtree_check,no_root_squash",
                     absl::StrCat("127.0.0.1:", kBind)});
  };
  ASSERT_THAT(Mkdir(bind), IsOk());
  ASSERT_THAT(Mkdir(Outside(kNfsOfBind)), IsOk());
  ASSERT_THAT(bind_and_export(), IsOk());
  ASSERT_THAT(MountNfs(kBind, kNfsOfBind), IsOk());
  ASSERT_THAT(ReadFileToString(read), IsOkAndHolds(kAContents));

  // The bind mount stays.
  ASSERT_THAT(StopDaemon(), IsOk());
  ASSERT_THAT(StartDaemon(), IsOk());
  ASSERT_THAT(FlushExports(), IsOk());
  ASSERT_THAT(DropCaches(source_), IsOk());
  EXPECT_EQ(StatusToErrno(ReadFileToString(read).status()), EIO);
  // nfsd warns of the ENOTCONN of the dead mount, which it has no NFS error
  // for (fs/nfsd/vfs.c:nfserrno, Linux v6.18). The guest's end fails a test
  // for any warning in the log, so it goes once it is seen to be the one.
  ASSERT_OK_AND_ASSIGN(std::string log, KernelLog());
  EXPECT_THAT(KernelOopsReport(log), Contains(HasSubstr("nfserrno")));
  EXPECT_THAT(Klogctl(kSyslogActionClear, {}), IsOk());

  // The bind mount goes, and comes back over the new daemon's.
  ASSERT_THAT(Unexport(kBind), IsOk());
  // nfsd holds files of it for some time after the unexport.
  ASSERT_THAT(BackingUmount2(bind, MNT_DETACH), IsOk());
  ASSERT_THAT(StopDaemon(), IsOk());
  ASSERT_THAT(StartDaemon(), IsOk());
  ASSERT_THAT(bind_and_export(), IsOk());
  ASSERT_THAT(FlushExports(), IsOk());
  EXPECT_THAT(ReadFileToString(read), IsOkAndHolds(kAContents));

  EXPECT_THAT(InDebian({"/bin/umount", "-f", std::string(kNfsOfBind)}), IsOk());
  EXPECT_THAT(Unexport(kBind), IsOk());
  EXPECT_THAT(BackingUmount2(bind, MNT_DETACH), IsOk());
}

// A handle is the source's inode number and generation, so the next daemon
// finds its file though the database is lost (docs/design.md, "Identity").
TEST_F(NfsTest, AnOpenFileOutlivesAWipedCache) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor held,
                       BackingOpenat(DirFd::kCwd, OverNfs(kAName), O_RDONLY));
  ASSERT_OK_AND_ASSIGN(int64_t confirms, NfsClientCalls("SETCLIENTID_CONFIRM"));

  ASSERT_THAT(StopDaemon(), IsOk());
  for (std::string_view suffix : {"", "-wal", "-shm", "-journal"}) {
    ASSERT_THAT(
        OkIfErrno(BackingUnlinkat(DirFd::kCwd, absl::StrCat(db_, suffix), 0),
                  ENOENT),
        IsOk());
  }
  ASSERT_THAT(StartDaemon(), IsOk());
  ASSERT_THAT(FlushExports(), IsOk());
  // nfsd reads a file it has open without looking at its handle again, so the
  // server starts afresh.
  ASSERT_THAT(Stack()->RestartNfsd(), IsOk());
  ASSERT_THAT(DropCaches(source_), IsOk());

  // An open waits until the client has recovered its state from the restart
  // (fs/nfs/nfs4state.c:nfs4_wait_clnt_recover).
  EXPECT_THAT(ReadFileToString(OverNfs("/file_0.txt")),
              IsOkAndHolds("tree content 0"));
  EXPECT_THAT(NfsClientCalls("SETCLIENTID_CONFIRM"),
              IsOkAndHolds(confirms + 1));

  ASSERT_OK_AND_ASSIGN(int64_t reads, NfsClientCalls("READ"));
  EXPECT_THAT(ReadAllFromBacking(held), IsOkAndHolds(kAContents));
  // Not from the client's cache.
  EXPECT_THAT(NfsClientCalls("READ"), IsOkAndHolds(Gt(reads)));

  ASSERT_THAT(held.Close(), IsOk());
  ASSERT_THAT(InDebian({"/bin/umount", std::string(kNfs)}), IsOk());
  ASSERT_THAT(MountNfs(export_, kNfs), IsOk());
  EXPECT_THAT(ReadFileToString(OverNfs(kAName)), IsOkAndHolds(kAContents));
}

// A subvolume made below the source while dcfs runs.
TEST_F(NfsTest, ASubvolumeIsAStub) {
  ASSERT_OK_AND_ASSIGN(struct statfs fs, syscalls::statfs(TestTmp()));
  if (static_cast<uint32_t>(fs.f_type) != BTRFS_SUPER_MAGIC) {
    GTEST_SKIP() << "needs btrfs subvolumes";
  }
  std::string d = absl::StrCat(source_, "/d");
  ASSERT_THAT(MakeSubvolume(d, "subvol"), IsOk());
  ASSERT_THAT(WriteFile(absl::StrCat(d, "/subvol/inside"), "inside"), IsOk());
  EXPECT_THAT(ListDirectory(OverNfs("/d")), IsOkAndHolds(Contains("subvol")));
  // Only that it fails: the client sees nfsd's own choice for ENOTSUP
  // (nfserrno).
  EXPECT_THAT(ReadFileToString(OverNfs("/d/subvol/inside")), Not(IsOk()));
}

}  // namespace
}  // namespace dcfs
