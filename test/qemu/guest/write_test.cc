// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// File contents through dcfs: writes, a 64 MiB one with passthrough, several
// opens of one file, fsync, fallocate, xattrs, ACLs, a capability, and stores
// through a shared mapping. What each does is on the backing filesystem, and
// what dcfs then says of the file is what that says, from the cache alone.
// One test: its run is traced too (trace_write_test).
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/falloc.h>
#include <linux/posix_acl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/posix_acl.h"
#include "test/qemu/guest/shown_xattrs.h"
#include "test/qemu/guest/tree_listing.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Gt;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr std::string_view kMnt = "/mnt";
constexpr std::string_view kAcl = "system.posix_acl_access";
constexpr std::string_view kCapability = "security.capability";
constexpr size_t kPage = 4096;
constexpr size_t kMebibyte = size_t{1} << 20U;
// chosen: a user that is not root.
constexpr uid_t kUser = 1000;

std::string Mnt(std::string_view name) { return absl::StrCat(kMnt, "/", name); }

// Writes `text` with writes of at most `chunk` bytes.
absl::Status WriteAll(const FileDescriptor &file, std::string_view text,
                      size_t chunk) {
  while (!text.empty()) {
    std::string_view next = text.substr(0, chunk);
    ASSIGN_OR_RETURN(size_t n, BackingWrite(file, next.data(), next.size()));
    text.remove_prefix(n);
  }
  return absl::OkStatus();
}

// Opens the file at `path` with `flags` too, writes `text` and closes it.
absl::Status Write(const std::string &path, int flags, std::string_view text) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, path, O_WRONLY | flags));
  RETURN_IF_ERROR(WriteAll(file, text, kPage));
  return file.Close();
}

absl::StatusOr<absl::Time> MtimeOf(const std::string &path) {
  ASSIGN_OR_RETURN(struct stat st, syscalls::stat(path));
  return absl::TimeFromTimespec(st.st_mtim);
}

std::vector<uint8_t> Bytes(std::string_view text) {
  std::vector<uint8_t> bytes(text.begin(), text.end());
  return bytes;
}

// security.capability's value for CAP_NET_RAW.
std::vector<uint8_t> NetRaw() {
  // struct vfs_cap_data, whose numbers are little-endian: the revision, and
  // the low halves of the permitted and inheritable sets, then the high ones.
  std::vector<uint8_t> value;
  for (uint32_t word :
       {uint32_t{VFS_CAP_REVISION_2}, uint32_t{1} << uint32_t{CAP_NET_RAW},
        uint32_t{0}, uint32_t{0}, uint32_t{0}}) {
    PutLittleEndian(value, word, sizeof(word));
  }
  return value;
}

// A shared mapping of a file's first page.
class Mapping {
 public:
  static absl::StatusOr<Mapping> Of(const FileDescriptor &file) {
    ASSIGN_OR_RETURN(void *page,
                     syscalls::mmap(nullptr, kPage, PROT_READ | PROT_WRITE,
                                    MAP_SHARED, file, 0));
    return Mapping(static_cast<std::byte *>(page));
  }
  void Store() const { *page_ = std::byte{'x'}; }
  absl::Status Unmap() const { return syscalls::munmap(page_, kPage); }

 private:
  explicit Mapping(std::byte *absl_nonnull page) : page_(page) {}
  std::byte *absl_nonnull page_;
};

class WriteTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_THAT(Mkdir(source_), IsOk());
    // A directory that dcfs did not make.
    ASSERT_THAT(Mkdir(Src("old")), IsOk());
    ASSERT_THAT(CountInto(daemon_.counters), IsOk());
    ASSERT_THAT(Start(), IsOk());
  }

  void TearDown() override {
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  absl::Status Start() {
    ASSIGN_OR_RETURN(mount_, StartDcfsMount({.source = source_,
                                             .mountpoint = std::string(kMnt),
                                             .cache_db = "/cache/dcfs.db"}));
    ASSIGN_OR_RETURN(daemon_.pid, mount_->Running());
    return absl::OkStatus();
  }

  std::string Src(std::string_view name) const {
    return absl::StrCat(source_, "/", name);
  }

  // Leaves the kernel with nothing of the mount and of the source.
  absl::Status DropAll() const {
    RETURN_IF_ERROR(WaitForReleases(daemon_));
    RETURN_IF_ERROR(DropCachesQuiesced(source_));
    return WaitForForgets(daemon_);
  }

  // `name` has `size` on the backing filesystem and in the cache.
  void ExpectSize(std::string_view name, size_t bytes) const {
    off_t size = static_cast<off_t>(bytes);
    EXPECT_THAT(FileSize(Src(name)), IsOkAndHolds(size)) << name;
    ASSERT_THAT(DropAll(), IsOk());
    ASSERT_OK_AND_ASSIGN(uint64_t before, CostCgroupReadRequests("vdb"));
    EXPECT_THAT(FileSize(Mnt(name)), IsOkAndHolds(size)) << name;
    EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(before)) << name;
  }

  void ExpectSameXattrs(std::string_view name) const {
    ASSERT_OK_AND_ASSIGN(std::string backing, ShownXattrs(Src(name)));
    EXPECT_THAT(ShownXattrs(Mnt(name)), IsOkAndHolds(backing)) << name;
  }

  void WriteSmall() const {
    constexpr std::string_view kBoth = "hi\nmore\n";
    std::string_view first = kBoth.substr(0, kBoth.find('\n') + 1);
    std::string_view second = kBoth.substr(first.size());
    ASSERT_THAT(Write(Mnt("f"), O_CREAT | O_EXCL, first), IsOk());
    ExpectSize("f", first.size());
    ASSERT_THAT(Write(Mnt("f"), O_APPEND, second), IsOk());
    EXPECT_THAT(ReadFileToString(Src("f")), IsOkAndHolds(kBoth));
    EXPECT_THAT(ReadFileToString(Mnt("f")), IsOkAndHolds(kBoth));
    ExpectSize("f", kBoth.size());
    // In place, with no truncation.
    ASSERT_THAT(Write(Mnt("f"), 0, std::string(kPage, '\0')), IsOk());
    ExpectSize("f", kPage);
    // The kernel sends a SETATTR of the size before this open.
    ASSERT_THAT(Write(Mnt("f"), O_TRUNC, ""), IsOk());
    ExpectSize("f", 0);
  }

  // Without passthrough the daemon gets a WRITE for each MiB.
  void WriteLarge() const {
    constexpr size_t kBytes = 64 * kMebibyte;
    // chosen: writes of several times the largest WRITE.
    constexpr size_t kChunk = 16 * kMebibyte;
    // chosen: a prime, so that no two pages are alike.
    constexpr size_t kPeriod = 251;
    std::string text(kBytes, '\0');
    for (size_t i = 0; i < text.size(); ++i) {
      text[i] = static_cast<char>(i % kPeriod);
    }
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor file,
        BackingOpenat(DirFd::kCwd, Mnt("big"), O_WRONLY | O_CREAT, 0644));
    ASSERT_OK_AND_ASSIGN(int64_t before, Counter(daemon_, "request.WRITE"));
    ASSERT_THAT(WriteAll(file, text, kChunk), IsOk());
    ASSERT_THAT(file.Close(), IsOk());
    ASSERT_OK_AND_ASSIGN(int64_t after, Counter(daemon_, "request.WRITE"));
    EXPECT_LT(after - before, int64_t{kBytes / kMebibyte / 2});
    for (const std::string &path : {Src("big"), Mnt("big")}) {
      ASSERT_OK_AND_ASSIGN(std::string found, ReadFileToString(path));
      // Not EXPECT_EQ, which would print both.
      EXPECT_TRUE(found == text) << path;
    }
  }

  // The kernel refuses a second backing file of one inode, so every open
  // shares one.
  void OpenTwice() const {
    ASSERT_OK_AND_ASSIGN(FileDescriptor reader,
                         BackingOpenat(DirFd::kCwd, Mnt("f"), O_RDONLY));
    EXPECT_THAT(ReadFileToString(Mnt("f")), IsOkAndHolds(""));
    ASSERT_THAT(Write(Mnt("f"), O_TRUNC, "newcontent\n"), IsOk());
    char first = '\0';
    EXPECT_THAT(BackingRead(reader, &first, 1), IsOkAndHolds(1));
    EXPECT_EQ(first, 'n');
    EXPECT_THAT(ReadFileToString(Src("f")), IsOkAndHolds("newcontent\n"));

    // The writer's close shows the size, though the reader is still open.
    ASSERT_THAT(Write(Mnt("f"), O_TRUNC, kDigits), IsOk());
    EXPECT_THAT(FileSize(Mnt("f")), IsOkAndHolds(kDigits.size()));
    EXPECT_THAT(ReadFileToString(Src("f")), IsOkAndHolds(kDigits));
    ASSERT_THAT(reader.Close(), IsOk());
  }

  void Fsync() const {
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor file,
        BackingOpenat(DirFd::kCwd, Mnt("fsyncfile"), O_WRONLY | O_CREAT, 0644));
    ASSERT_THAT(WriteAll(file, std::string(kPage, '\0'), kPage), IsOk());
    EXPECT_THAT(BackingFsync(file), IsOk());
    ASSERT_THAT(file.Close(), IsOk());
    ExpectSize("fsyncfile", kPage);
  }

  static absl::Status Allocate(int mode, off_t offset) {
    ASSIGN_OR_RETURN(FileDescriptor file,
                     BackingOpenat(DirFd::kCwd, Mnt("allocfile"), O_WRONLY));
    RETURN_IF_ERROR(BackingFallocate(file, mode, offset, kMebibyte));
    return file.Close();
  }

  void Fallocate() const {
    ASSERT_THAT(WriteFile(Mnt("allocfile")), IsOk());
    ASSERT_THAT(Allocate(0, 0), IsOk());
    ExpectSize("allocfile", kMebibyte);
    ASSERT_THAT(Allocate(FALLOC_FL_KEEP_SIZE, kMebibyte), IsOk());
    ExpectSize("allocfile", kMebibyte);

    ASSERT_OK_AND_ASSIGN(struct stat full, syscalls::stat(Src("allocfile")));
    ASSERT_THAT(Allocate(FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 0),
                IsOk());
    ASSERT_OK_AND_ASSIGN(struct stat holed, syscalls::stat(Src("allocfile")));
    EXPECT_LT(holed.st_blocks, full.st_blocks);
    ExpectSize("allocfile", kMebibyte);
    ASSERT_OK_AND_ASSIGN(struct stat served, syscalls::stat(Mnt("allocfile")));
    EXPECT_EQ(served.st_blocks, holed.st_blocks);
  }

  void Xattrs() const {
    ASSERT_THAT(WriteFile(Mnt("xf")), IsOk());
    ASSERT_THAT(BackingSetxattr(Mnt("xf"), "user.a", Bytes("v"), 0), IsOk());
    EXPECT_THAT(XattrOf(Src("xf"), "user.a"), IsOkAndHolds(Bytes("v")));
    ASSERT_THAT(DropAll(), IsOk());
    ASSERT_OK_AND_ASSIGN(uint64_t before, CostCgroupReadRequests("vdb"));
    EXPECT_THAT(XattrOf(Mnt("xf"), "user.a"), IsOkAndHolds(Bytes("v")));
    EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(before));
    ExpectSameXattrs("xf");

    ASSERT_THAT(BackingRemovexattr(Mnt("xf"), "user.a"), IsOk());
    EXPECT_EQ(StatusToErrno(XattrOf(Src("xf"), "user.a").status()), ENODATA);
    EXPECT_EQ(StatusToErrno(BackingRemovexattr(Mnt("xf"), "user.a")), ENODATA);

    ASSERT_THAT(Mkdir(Mnt("xdir")), IsOk());
    ASSERT_THAT(BackingSetxattr(Mnt("xdir"), "user.d", Bytes("yes"), 0),
                IsOk());
    EXPECT_THAT(XattrOf(Src("xdir"), "user.d"), IsOkAndHolds(Bytes("yes")));

    // The symlink itself, which may not have an xattr of this namespace.
    ASSERT_THAT(BackingSymlinkat("xf", DirFd::kCwd, Mnt("xlink")), IsOk());
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor link,
        BackingOpenat(DirFd::kCwd, Mnt("xlink"), O_PATH | O_NOFOLLOW));
    EXPECT_EQ(StatusToErrno(
                  BackingSetxattr(ProcFdPath(link), "user.a", Bytes("v"), 0)),
              EPERM);
  }

  // What the backing filesystem stores is not always what was set.
  void Acls() const {
    ASSERT_THAT(WriteFile(Mnt("acl_min")), IsOk());
    // It says what the mode says, so nothing is stored.
    std::vector<uint8_t> minimal =
        PosixAcl({{.tag = ACL_USER_OBJ, .perm = ACL_READ | ACL_WRITE},
                  {.tag = ACL_GROUP_OBJ, .perm = ACL_READ},
                  {.tag = ACL_OTHER, .perm = ACL_READ}});
    ASSERT_THAT(BackingSetxattr(Mnt("acl_min"), kAcl, minimal, 0), IsOk());
    EXPECT_EQ(StatusToErrno(XattrOf(Src("acl_min"), kAcl).status()), ENODATA);
    EXPECT_EQ(StatusToErrno(XattrOf(Mnt("acl_min"), kAcl).status()), ENODATA);

    ASSERT_THAT(WriteFile(Mnt("acl_chmod")), IsOk());
    ASSERT_THAT(BackingSetxattr(Mnt("acl_chmod"), kAcl, SearchedBy(kUser), 0),
                IsOk());
    ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> set,
                         XattrOf(Src("acl_chmod"), kAcl));
    EXPECT_THAT(XattrOf(Mnt("acl_chmod"), kAcl), IsOkAndHolds(set));
    // The mask takes the group's bits of the new mode.
    ASSERT_THAT(BackingFchmodat(DirFd::kCwd, Mnt("acl_chmod"), 0640, 0),
                IsOk());
    ASSERT_OK_AND_ASSIGN(std::vector<uint8_t> masked,
                         XattrOf(Src("acl_chmod"), kAcl));
    EXPECT_NE(masked, set);
    EXPECT_THAT(XattrOf(Mnt("acl_chmod"), kAcl), IsOkAndHolds(masked));
  }

  // A chown, a truncate and a write each take security.capability away.
  void Capabilities() const {
    for (std::string_view name : {"cap_chown", "cap_truncate", "cap_write"}) {
      ASSERT_THAT(WriteFile(Mnt(name)), IsOk());
      ASSERT_THAT(BackingSetxattr(Mnt(name), kCapability, NetRaw(), 0), IsOk());
      EXPECT_THAT(XattrOf(Src(name), kCapability), IsOkAndHolds(NetRaw()));
    }
    ASSERT_THAT(BackingFchownat(DirFd::kCwd, Mnt("cap_chown"), kUser, 0, 0),
                IsOk());
    ASSERT_THAT(BackingTruncate(Mnt("cap_truncate"), 5), IsOk());
    ASSERT_THAT(Write(Mnt("cap_write"), O_APPEND, "data\n"), IsOk());
    for (std::string_view name : {"cap_chown", "cap_truncate", "cap_write"}) {
      EXPECT_EQ(StatusToErrno(XattrOf(Src(name), kCapability).status()),
                ENODATA)
          << name;
      EXPECT_EQ(StatusToErrno(XattrOf(Mnt(name), kCapability).status()),
                ENODATA)
          << name;
    }
  }

  // The failed mkdir leaves the name known: its ".." is found with no read,
  // and listed with none, as it was listed before.
  void MkdirTwice() const {
    ASSERT_THAT(Mkdir(Mnt("d1")), IsOk());
    ASSERT_THAT(Mkdir(Mnt("d1")), StatusIs(absl::StatusCode::kAlreadyExists));
    ASSERT_THAT(ListDirectory(kMnt), IsOk());
    ASSERT_THAT(DropAll(), IsOk());
    ASSERT_OK_AND_ASSIGN(uint64_t before, CostCgroupReadRequests("vdb"));
    EXPECT_THAT(ListDirectory(Mnt("d1/..")), IsOk());
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor directory,
        BackingOpenat(DirFd::kCwd, Mnt("d1"), O_RDONLY | O_DIRECTORY));
    EXPECT_THAT(BackingOpenat(directory, "..", O_RDONLY | O_DIRECTORY), IsOk());
    EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(before));
  }

  // Makes the file `name`, a page long and with an mtime of long ago.
  static absl::StatusOr<FileDescriptor> MakeOldPage(std::string_view name) {
    RETURN_IF_ERROR(WriteFile(Mnt(name), std::string(kPage, '\0')));
    struct timespec times[2] = {absl::ToTimespec(kLongAgo),
                                absl::ToTimespec(kLongAgo)};
    RETURN_IF_ERROR(BackingUtimensat(DirFd::kCwd, Mnt(name), times, 0));
    return BackingOpenat(DirFd::kCwd, Mnt(name), O_RDWR);
  }

  void ExpectNewMtime(std::string_view name) const {
    ASSERT_OK_AND_ASSIGN(absl::Time stored, MtimeOf(Src(name)));
    EXPECT_GT(stored, kLongAgo) << name;
    EXPECT_THAT(MtimeOf(Mnt(name)), IsOkAndHolds(stored)) << name;
  }

  // The kernel tells dcfs nothing of a store through a mapping. While the file
  // is open for writing it asks for the attributes each time.
  void StoreWhileOpen() const {
    ASSERT_OK_AND_ASSIGN(FileDescriptor file, MakeOldPage("mm"));
    ASSERT_OK_AND_ASSIGN(Mapping mapping, Mapping::Of(file));
    EXPECT_THAT(MtimeOf(Mnt("mm")), IsOkAndHolds(kLongAgo));
    mapping.Store();
    ExpectNewMtime("mm");
    ASSERT_THAT(mapping.Unmap(), IsOk());
    ASSERT_THAT(file.Close(), IsOk());
    ASSERT_THAT(syscalls::unlink(Mnt("mm")), IsOk());
  }

  // After the last close, dcfs looks again when the kernel lets go of the
  // inode, which the mapping prevents until it goes.
  void StoreAfterTheClose() const {
    ASSERT_OK_AND_ASSIGN(FileDescriptor file, MakeOldPage("mm2"));
    ASSERT_OK_AND_ASSIGN(Mapping mapping, Mapping::Of(file));
    ASSERT_THAT(file.Close(), IsOk());
    EXPECT_THAT(MtimeOf(Mnt("mm2")), IsOkAndHolds(kLongAgo));
    mapping.Store();
    ASSERT_THAT(mapping.Unmap(), IsOk());
    ASSERT_THAT(DropAll(), IsOk());
    ExpectNewMtime("mm2");
    EXPECT_THAT(mount_->Log(), IsOkAndHolds(Not(HasSubstr("out-of-band"))));
    ASSERT_THAT(syscalls::unlink(Mnt("mm2")), IsOk());
  }

  void ExpectListedFromTheCache(const std::vector<std::string> &listing) const {
    ASSERT_THAT(DropAll(), IsOk());
    ASSERT_OK_AND_ASSIGN(uint64_t before, CostCgroupReadRequests("vdb"));
    EXPECT_THAT(Listing(kMnt), IsOkAndHolds(listing));
    EXPECT_THAT(XattrOf(Mnt("xdir"), "user.d"), IsOkAndHolds(Bytes("yes")));
    EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(before));
    // The counter sees a read.
    EXPECT_THAT(FileSize(Src("fsyncfile")), IsOkAndHolds(kPage));
    EXPECT_THAT(ReadFileToString(Src("fsyncfile")), IsOk());
    EXPECT_THAT(CostCgroupReadRequests("vdb"), IsOkAndHolds(Gt(before)));
  }

  static constexpr std::string_view kDigits = "0123456789";
  static constexpr absl::Time kLongAgo = absl::FromUnixSeconds(1'000'000'000);

  std::string source_ = absl::StrCat(TestTmp(), "/src");
  DaemonCounters daemon_ = {.counters = "/tmp/counters",
                            .mount = std::string(kMnt)};
  std::unique_ptr<DaemonMount> absl_nullable mount_;
};

TEST_F(WriteTest, WhatIsWrittenIsOnTheBackingAndInTheCache) {
  ASSERT_NO_FATAL_FAILURE(WriteSmall());
  ASSERT_NO_FATAL_FAILURE(WriteLarge());
  ASSERT_NO_FATAL_FAILURE(OpenTwice());
  ASSERT_NO_FATAL_FAILURE(Fsync());
  ASSERT_NO_FATAL_FAILURE(Fallocate());
  ASSERT_NO_FATAL_FAILURE(Xattrs());
  ASSERT_NO_FATAL_FAILURE(Acls());
  ASSERT_NO_FATAL_FAILURE(Capabilities());
  ASSERT_NO_FATAL_FAILURE(MkdirTwice());
  ASSERT_NO_FATAL_FAILURE(StoreWhileOpen());
  ASSERT_NO_FATAL_FAILURE(StoreAfterTheClose());

  ASSERT_OK_AND_ASSIGN(std::vector<std::string> listing, Listing(source_));
  EXPECT_THAT(Listing(kMnt), IsOkAndHolds(listing));
  ASSERT_NO_FATAL_FAILURE(ExpectListedFromTheCache(listing));

  ASSERT_THAT(StopDcfsMount(*mount_, kMnt), IsOk());
  mount_.reset();
  ASSERT_THAT(Start(), IsOk());
  ExpectListedFromTheCache(listing);
  EXPECT_THAT(ReadFileToString(Mnt("f")), IsOkAndHolds(kDigits));
}

}  // namespace
}  // namespace dcfs
