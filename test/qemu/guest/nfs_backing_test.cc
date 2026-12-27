// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What an NFS client's mount offers as a backing of dcfs: identity, handles and
// generations, and what a server's restart, a moved export and another fsid do
// to them (docs/design.md, "Backings without a filesystem UUID"). The server is
// the guest's own knfsd over ext4, the client a loopback mount of NFSv4.2. No
// dcfs runs.
#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/stat.h>
#include <sys/mount.h>  // IWYU pragma: keep (the mount's flags)
#include <sys/stat.h>
#include <sys/statfs.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/base/nullability.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/mountinfo.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/cthon04_test.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/kernel_facts_nfs.h"
#include "test/qemu/guest/nfs_server.h"
#include "tools/base/nfs_stock_trace.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

constexpr std::string_view kDevice = "/dev/dcfs-scsi/sdb";
constexpr std::string_view kExport = "/exp";
constexpr std::string_view kMovedExport = "/exp2";
constexpr std::string_view kOptions = "no_subtree_check,no_root_squash";
constexpr std::string_view kText = "of the file a.txt";

// The client's handle (fs/nfs/export.c:nfs_encode_fh, Linux v6.18): the
// fileid's high and low words, the file type, then the server's own handle.
constexpr size_t kWord = sizeof(uint32_t);

uint32_t WordOf(const Handle &handle, size_t index) {
  std::string_view bytes = handle.Bytes();
  if (bytes.size() < (index + 1) * kWord) return 0;
  // In the byte order of the machine, which is x86's here.
  constexpr int kByteBits = 8;
  uint32_t word = 0;
  for (size_t i = kWord; i-- > 0;) {
    word =
        (word << kByteBits) | static_cast<uint8_t>(bytes[(index * kWord) + i]);
  }
  return word;
}

uint64_t FileidOf(const Handle &handle) {
  constexpr int kWordBits = 32;
  return (uint64_t{WordOf(handle, 0)} << kWordBits) | WordOf(handle, 1);
}

size_t TimesIn(std::string_view bytes, std::string_view part) {
  size_t times = 0;
  for (size_t at = bytes.find(part); at != std::string_view::npos;
       at = bytes.find(part, at + 1)) {
    ++times;
  }
  return times;
}

// "<inode> <size>" of what `handle` opens on `mount`.
absl::StatusOr<std::string> Reopen(const std::string &mount,
                                   const Handle &handle) {
  ASSIGN_OR_RETURN(FileDescriptor root,
                   BackingOpenat(DirFd::kCwd, mount, O_RDONLY | O_DIRECTORY));
  ASSIGN_OR_RETURN(FileDescriptor fd, handle.Open(root, O_PATH));
  ASSIGN_OR_RETURN(struct stat st, BackingFstat(fd));
  return absl::StrCat(st.st_ino, " ", st.st_size);
}

absl::Status MakeDirectoryIfAbsent(const std::string &path) {
  return OkIfErrno(Mkdir(path), EEXIST);
}

absl::StatusOr<struct stat> Stat(const std::string &path) {
  return BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW);
}

// The source that mountinfo names for the mount at `mount_point`.
absl::StatusOr<std::string> SourceOf(std::string_view mount_point) {
  ASSIGN_OR_RETURN(std::string mounts, ReadProcFile("/proc/self/mountinfo"));
  for (std::string_view text : absl::StrSplit(mounts, '\n')) {
    std::optional<MountinfoLine> line = ParseMountinfoLine(text);
    if (line.has_value() && line->mount_point == mount_point) {
      return std::string(line->source);
    }
  }
  return NotFoundErrorBuilder() << "no mount at " << mount_point;
}

// The birth time as `stat -c %W` asks for it, without forcing the client to
// ask the server.
absl::StatusOr<struct statx> BirthTime(const std::string &path) {
  return BackingStatx(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW, STATX_BTIME);
}

std::string DescribeBirthTime(const struct statx &sx) {
  return absl::StrCat("mask ", (sx.stx_mask & STATX_BTIME) != 0 ? "with" : "no",
                      " btime, ", sx.stx_btime.tv_sec, ".",
                      sx.stx_btime.tv_nsec);
}

class NfsBackingTest : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    absl::StatusOr<std::unique_ptr<NfsStack>> stack = NfsStack::Start();
    ASSERT_THAT(stack, IsOk());
    Stack() = *std::move(stack);
    EXPECT_EQ(RunNfsStockTrace("arm"), 0);
  }
  static void TearDownTestSuite() {
    EXPECT_EQ(RunNfsStockTrace("disarm"), 0);
    Stack().reset();
  }

  static std::unique_ptr<NfsStack> absl_nullable &Stack() {
    static absl::NoDestructor<std::unique_ptr<NfsStack>> stack;
    return *stack;
  }

  // The disk mounted at the first export's path in the image, with a file and a
  // directory, exported with fsid=1, and a client's mount of it.
  void SetUp() override {
    ASSERT_NE(Stack(), nullptr);
    ASSERT_THAT(MountDisk(kExport), IsOk());
    ASSERT_THAT(WriteFile(OnServer("/a.txt"), kText), IsOk());
    ASSERT_THAT(MakeDirectoryIfAbsent(OnServer("/d")), IsOk());
    ASSERT_THAT(Export(kExport, ",fsid=1"), IsOk());
    ASSERT_OK_AND_ASSIGN(nfs_, MountNfs(kExport));
  }

  void TearDown() override {
    for (const std::string &mount : mounts_) {
      EXPECT_THAT(InDebian({"/bin/umount", "-f", mount}), IsOk());
    }
    EXPECT_THAT(TakeDiskOut(), IsOk());
    EXPECT_THAT(Stack()->StartNfsdThreads(), IsOk());
  }

  static absl::Status Export(std::string_view path, std::string_view extra) {
    return InDebian({"/usr/sbin/exportfs", "-o",
                     absl::StrCat("rw,sync,", kOptions, extra),
                     absl::StrCat("127.0.0.1:", path)});
  }

  static absl::Status UnexportAll() {
    return InDebian({"/usr/sbin/exportfs", "-ua"});
  }

  std::string OnServer(std::string_view name) const {
    return absl::StrCat(Outside(at_), name);
  }

  absl::StatusOr<std::string> MountNfs(std::string_view path) {
    std::string inside = absl::StrCat("/nfs/", mounts_.size());
    RETURN_IF_ERROR(MakeDirectoryIfAbsent(Outside(inside)));
    RETURN_IF_ERROR(InDebian(Command(
        "/bin/mount",
        NfsMountArgs(NfsClientVersion::kV42, absl::StrCat("127.0.0.1:", path),
                     inside, "hard"))));
    mounts_.push_back(inside);
    return Outside(inside);
  }

  absl::Status MountDisk(std::string_view at) {
    RETURN_IF_ERROR(MakeDirectoryIfAbsent(Outside(at)));
    RETURN_IF_ERROR(BackingMount(std::string(kDevice).c_str(), Outside(at),
                                 "ext4", 0, nullptr));
    at_ = std::string(at);
    return absl::OkStatus();
  }

  // Unexports everything, stops nfsd, which holds what it served, and unmounts
  // the disk: the server then has nothing of it in memory.
  absl::Status TakeDiskOut() {
    RETURN_IF_ERROR(Stack()->StopNfsdThreads());
    RETURN_IF_ERROR(UnexportAll());
    return BackingUmount2(Outside(at_), 0);
  }

  std::string at_;   // the disk's mount point, in the image
  std::string nfs_;  // the client's first mount
  std::vector<std::string> mounts_;
};

// The first test: the kernel's own NFS tracepoints record from before the
// first operation of a client to the two queries (tools/base/nfs_stock_trace.h)
// and tell, if these ever differ again, what the client was told.
TEST_F(NfsBackingTest, ABirthTimeIsTheServers) {
  absl::StatusOr<struct statx> client = BirthTime(absl::StrCat(nfs_, "/a.txt"));
  absl::StatusOr<struct statx> server = BirthTime(OnServer("/a.txt"));
  EXPECT_EQ(RunNfsStockTrace("freeze"), 0);
  ASSERT_THAT(client, IsOk());
  ASSERT_THAT(server, IsOk());
  EXPECT_EQ(DescribeBirthTime(*client), DescribeBirthTime(*server));
  EXPECT_NE(client->stx_mask & STATX_BTIME, 0u);
  EXPECT_EQ(RunNfsStockTrace("verify"), 0);
  // The timeouts of the mount's attribute cache are among its options.
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> block, MountBlock(nfs_));
  EXPECT_THAT(block, Contains(HasSubstr("acregmin=")));
  if (HasFailure()) {
    EXPECT_EQ(RunNfsStockTrace("dump"), 0);
    LOG(INFO) << absl::StrJoin(block, "\n");
  }
}

TEST_F(NfsBackingTest, AMountHasNoIdentity) {
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor root,
      BackingOpenat(DirFd::kCwd, nfs_, O_RDONLY | O_DIRECTORY));
  struct fsuuid2 uuid = {};
  EXPECT_EQ(StatusToErrno(BackingIoctl<FS_IOC_GETFSUUID>(root, &uuid).status()),
            ENOTTY);
  ASSERT_OK_AND_ASSIGN(struct statfs fs, BackingFstatfs(root));
  EXPECT_EQ(absl::StrCat(fs.f_fsid.__val[0], " ", fs.f_fsid.__val[1]), "0 0");
  EXPECT_THAT(SourceOf(nfs_),
              IsOkAndHolds(absl::StrCat("127.0.0.1:", kExport)));
}

TEST_F(NfsBackingTest, AHandleHoldsTheServersHandle) {
  std::string path = absl::StrCat(nfs_, "/a.txt");
  ASSERT_OK_AND_ASSIGN(struct stat st, Stat(path));
  ASSERT_OK_AND_ASSIGN(struct stat at_server, Stat(OnServer("/a.txt")));
  EXPECT_EQ(st.st_ino, at_server.st_ino);

  ASSERT_OK_AND_ASSIGN(Handle handle, Handle::Of(path));
  EXPECT_EQ(static_cast<size_t>(handle.Type()) * kWord, handle.Bytes().size());
  EXPECT_EQ(FileidOf(handle), st.st_ino);
  EXPECT_EQ(WordOf(handle, 2), uint32_t{S_IFREG});
  // On ext4 the inode's number and generation (FILEID_INO32_GEN).
  ASSERT_OK_AND_ASSIGN(Handle servers, Handle::Of(OnServer("/a.txt")));
  ASSERT_THAT(servers.Bytes(), Not(IsEmpty()));
  EXPECT_EQ(TimesIn(handle.Bytes(), servers.Bytes()), 1u);
  EXPECT_THAT(Handle::Of(absl::StrCat(nfs_, "/d")), IsOk());
  EXPECT_THAT(Handle::Of(nfs_), IsOk());

  std::string opened = absl::StrCat(st.st_ino, " ", kText.size());
  EXPECT_THAT(Reopen(nfs_, handle), IsOkAndHolds(opened));
  // With the inode dropped, the client asks the server.
  ASSERT_THAT(DropCaches(Outside(at_)), IsOk());
  ASSERT_OK_AND_ASSIGN(int64_t before, NfsClientCalls("GETATTR"));
  EXPECT_THAT(Reopen(nfs_, handle), IsOkAndHolds(opened));
  EXPECT_THAT(NfsClientCalls("GETATTR"), IsOkAndHolds(Gt(before)));
}

// ext4 gives the lowest free number of the group to the next file.
TEST_F(NfsBackingTest, TheHandleOfAReusedNumberIsStale) {
  ASSERT_THAT(WriteFile(OnServer("/r.txt"), "recycled"), IsOk());
  std::string path = absl::StrCat(nfs_, "/r.txt");
  ASSERT_OK_AND_ASSIGN(struct stat was, Stat(path));
  ASSERT_OK_AND_ASSIGN(Handle old, Handle::Of(path));
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, OnServer("/r.txt"), 0), IsOk());
  ASSERT_THAT(DropCaches(Outside(at_)), IsOk());
  ASSERT_THAT(WriteFile(OnServer("/n.txt"), "new"), IsOk());
  ASSERT_THAT(DropCaches(Outside(at_)), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat now, Stat(OnServer("/n.txt")));
  ASSERT_EQ(now.st_ino, was.st_ino) << "the number was not used again";

  EXPECT_EQ(StatusToErrno(Reopen(nfs_, old).status()), ESTALE);
  ASSERT_OK_AND_ASSIGN(Handle fresh, Handle::Of(absl::StrCat(nfs_, "/n.txt")));
  EXPECT_EQ(FileidOf(fresh), FileidOf(old));
  EXPECT_FALSE(fresh.SameBytes(old));
}

TEST_F(NfsBackingTest, AServersRestartKeepsHandlesAndOpenFiles) {
  constexpr size_t kBytes = size_t{4} << 20;
  constexpr size_t kFirstPart = size_t{64} << 10;
  std::string contents;
  for (int line = 0; contents.size() < kBytes; ++line) {
    absl::StrAppend(&contents, line, "\n");
  }
  ASSERT_THAT(WriteFile(OnServer("/content.bin"), contents), IsOk());
  ASSERT_OK_AND_ASSIGN(
      FileDescriptor held,
      BackingOpenat(DirFd::kCwd, absl::StrCat(nfs_, "/content.bin"), O_RDONLY));
  std::string first(kFirstPart, '\0');
  ASSERT_THAT(BackingRead(held, first.data(), first.size()),
              IsOkAndHolds(kFirstPart));
  // The client tells no generation. Here, as each test that opens a file waits
  // for the end of the server's grace period.
  uint32_t generation = 0;
  EXPECT_EQ(StatusToErrno(
                BackingIoctl<FS_IOC_GETVERSION>(held, &generation).status()),
            ENOTTY);
  std::string path = absl::StrCat(nfs_, "/a.txt");
  ASSERT_OK_AND_ASSIGN(struct stat st, Stat(path));
  ASSERT_OK_AND_ASSIGN(Handle handle, Handle::Of(path));

  ASSERT_THAT(TakeDiskOut(), IsOk());
  ASSERT_THAT(MountDisk(kExport), IsOk());
  ASSERT_THAT(Export(kExport, ",fsid=1"), IsOk());
  ASSERT_THAT(Stack()->StartNfsdThreads(), IsOk());
  ASSERT_THAT(DropCaches(Outside(at_)), IsOk());

  EXPECT_THAT(Reopen(nfs_, handle),
              IsOkAndHolds(absl::StrCat(st.st_ino, " ", kText.size())));
  ASSERT_OK_AND_ASSIGN(Handle after, Handle::Of(path));
  EXPECT_TRUE(after.SameBytes(handle));
  ASSERT_OK_AND_ASSIGN(std::string rest, ReadAllFromBacking(held));
  EXPECT_TRUE(absl::StrCat(first, rest) == contents);
}

TEST_F(NfsBackingTest, AnExportThatMovesKeepsItsHandles) {
  std::string path = absl::StrCat(nfs_, "/a.txt");
  ASSERT_OK_AND_ASSIGN(struct stat st, Stat(path));
  ASSERT_OK_AND_ASSIGN(Handle handle, Handle::Of(path));
  ASSERT_OK_AND_ASSIGN(Handle root, Handle::Of(nfs_));

  ASSERT_THAT(TakeDiskOut(), IsOk());
  ASSERT_THAT(MountDisk(kMovedExport), IsOk());
  ASSERT_THAT(Export(kMovedExport, ",fsid=1"), IsOk());
  ASSERT_THAT(Stack()->StartNfsdThreads(), IsOk());
  ASSERT_THAT(DropCaches(Outside(at_)), IsOk());

  std::string opened = absl::StrCat(st.st_ino, " ", kText.size());
  EXPECT_THAT(Reopen(nfs_, handle), IsOkAndHolds(opened));
  ASSERT_OK_AND_ASSIGN(std::string moved, MountNfs(kMovedExport));
  ASSERT_OK_AND_ASSIGN(Handle handle_moved,
                       Handle::Of(absl::StrCat(moved, "/a.txt")));
  EXPECT_TRUE(handle_moved.SameBytes(handle));
  ASSERT_OK_AND_ASSIGN(Handle root_moved, Handle::Of(moved));
  EXPECT_TRUE(root_moved.SameBytes(root));
  EXPECT_THAT(Reopen(moved, handle), IsOkAndHolds(opened));

  // To the client it is the same file system of the server, so both mounts are
  // of one superblock, and mountinfo names the first one's source for both.
  ASSERT_OK_AND_ASSIGN(struct stat first_root, Stat(nfs_));
  ASSERT_OK_AND_ASSIGN(struct stat moved_root, Stat(moved));
  EXPECT_EQ(first_root.st_dev, moved_root.st_dev);
  EXPECT_THAT(SourceOf(moved),
              IsOkAndHolds(absl::StrCat("127.0.0.1:", kExport)));
}

TEST_F(NfsBackingTest, AnotherFsidMakesEveryHandleStale) {
  ASSERT_OK_AND_ASSIGN(Handle handle, Handle::Of(absl::StrCat(nfs_, "/a.txt")));
  ASSERT_THAT(UnexportAll(), IsOk());
  ASSERT_THAT(Export(kExport, ",fsid=2"), IsOk());
  ASSERT_THAT(DropCaches(Outside(at_)), IsOk());
  EXPECT_EQ(StatusToErrno(Reopen(nfs_, handle).status()), ESTALE);
  // The mount's own root too.
  EXPECT_EQ(StatusToErrno(ListDirectory(nfs_).status()), ESTALE);
}

// The handle of an export's root is its fsid and no inode.
TEST_F(NfsBackingTest, TwoFileSystemsUnderOneFsidHaveOneRootHandle) {
  ASSERT_OK_AND_ASSIGN(Handle root, Handle::Of(nfs_));
  ASSERT_THAT(UnexportAll(), IsOk());
  ASSERT_THAT(Export(kSrc, ",fsid=1"), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string other, MountNfs(kSrc));
  ASSERT_OK_AND_ASSIGN(Handle other_root, Handle::Of(other));
  EXPECT_TRUE(other_root.SameBytes(root));
}

// Without fsid= it is the file system's UUID.
TEST_F(NfsBackingTest, TwoFileSystemsUnderTheirUuidsDiffer) {
  ASSERT_THAT(UnexportAll(), IsOk());
  ASSERT_THAT(Export(kExport, ""), IsOk());
  ASSERT_THAT(Export(kSrc, ""), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string one, MountNfs(kExport));
  ASSERT_OK_AND_ASSIGN(std::string other, MountNfs(kSrc));
  ASSERT_OK_AND_ASSIGN(Handle root, Handle::Of(one));
  ASSERT_OK_AND_ASSIGN(Handle other_root, Handle::Of(other));
  EXPECT_FALSE(root.SameBytes(other_root));
  ASSERT_OK_AND_ASSIGN(Handle handle, Handle::Of(absl::StrCat(one, "/a.txt")));
  ASSERT_OK_AND_ASSIGN(Handle servers, Handle::Of(OnServer("/a.txt")));
  EXPECT_THAT(handle.Bytes(), HasSubstr(servers.Bytes()));
}

}  // namespace
}  // namespace dcfs
