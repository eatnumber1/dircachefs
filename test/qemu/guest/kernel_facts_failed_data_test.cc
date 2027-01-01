// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the kernel shows of a file whose data it could not write, and the disk
// never has (row F3151). The metadata is synced after the failure, and then the
// power is lost (dm-flakey's drop_writes). The disk's stat is known before:
// - ext4 shows it: the size on the disk moves before the data is written
//   (fs/ext4/inode.c:mpage_map_and_submit_extent);
// - xfs shows all but the size (fs/xfs/xfs_aops.c:xfs_end_ioend leaves out
//   xfs_setfilesize), which its bulkstat has (fs/xfs/xfs_itable.c:
//   xfs_bulkstat_one_int, i_disk_size);
// - btrfs changes the inode's item only once the data is written
//   (fs/btrfs/inode.c:btrfs_finish_one_ordered), the times of the write with it
//   (fs/btrfs/file.c:btrfs_write_check): the item itself has to be asked for,
//   with BTRFS_IOC_TREE_SEARCH. It has every field of a stat
//   (fs/btrfs/inode.c:fill_inode_item).
// Citations are Linux v6.12, v6.18 and v7.3-rc7.
// No proof, and none tried: it is the kernel's answer.

#include <asm-generic/int-ll64.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/btrfs_tree.h>
#include <linux/falloc.h>
#include <linux/fs.h>
#include <linux/stat.h>
#include <sys/mman.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/fsync_facts.h"
#include "test/qemu/guest/guest.h"
#include "test/qemu/guest/xfs_bulkstat_header.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::AnyOf;
using ::testing::ElementsAreArray;

constexpr size_t kPage = 4096;
constexpr std::string_view kLittle = "little";

// What a stat says, by field.
struct Shown {
  uint64_t size = 0;
  uint64_t blocks = 0;
  uint64_t mode = 0;
  uint64_t uid = 0;
  uint64_t gid = 0;
  uint64_t nlink = 0;
  std::string atime;
  std::string mtime;
  std::string ctime;
  std::string btime;
};

std::string Time(int64_t sec, uint32_t nsec) {
  return absl::StrCat(sec, ".", nsec);
}

// The names of the fields that differ.
std::string Differing(const Shown &a, const Shown &b) {
  std::vector<std::string_view> names;
  if (a.size != b.size) names.emplace_back("size");
  if (a.blocks != b.blocks) names.emplace_back("blocks");
  if (a.mode != b.mode) names.emplace_back("mode");
  if (a.uid != b.uid || a.gid != b.gid) names.emplace_back("owner");
  if (a.nlink != b.nlink) names.emplace_back("nlink");
  if (a.atime != b.atime) names.emplace_back("atime");
  if (a.mtime != b.mtime) names.emplace_back("mtime");
  if (a.ctime != b.ctime) names.emplace_back("ctime");
  if (a.btime != b.btime) names.emplace_back("btime");
  return names.empty() ? "nothing" : absl::StrJoin(names, " ");
}

// What a file is before the write, and has on the disk.
enum class Before {
  kEmpty,
  kOnePage,
  kHoleThenPage,
  kPreallocatedWithin,  // zeros up to its end, in blocks that it has
  kPreallocatedBeyond,  // empty, with blocks beyond its end
  kCloned,              // one page, which another file shares
  kClonedAndOverwritten,
  kCompressedEmpty,
  // btrfs puts a compressed page into its tree if it is the whole file.
  kCompressedTwoPages,
  kNoCow,  // one page, which is written in place
};

enum class Write {
  kNone,
  kLittle,  // so little that btrfs puts it into its tree
  kPage,
  kMmap,
  kDirect,
};

// One kind of write.
struct Shape {
  std::string_view name;
  // The filesystems that have it, "" for all.
  std::string_view only = {};
  Before before;
  Write write;
  off_t at = 0;
  // No data is written for the disk to refuse: the filesystem has it in its
  // tree, or it is on the disk already.
  bool none_refused = false;
};

constexpr off_t kSecondPage = kPage;
constexpr off_t kThirdPage = 2 * off_t{kPage};
constexpr off_t kFarPage = 64 * off_t{kPage};

constexpr auto kShapes = std::to_array<Shape>({
    {.name = "new", .before = Before::kEmpty, .write = Write::kPage},
    {.name = "append",
     .before = Before::kOnePage,
     .write = Write::kPage,
     .at = kSecondPage},
    {.name = "overwrite", .before = Before::kOnePage, .write = Write::kPage},
    {.name = "hole", .before = Before::kHoleThenPage, .write = Write::kPage},
    {.name = "mmap overwrite",
     .before = Before::kOnePage,
     .write = Write::kMmap},
    {.name = "mmap hole",
     .before = Before::kHoleThenPage,
     .write = Write::kMmap},
    {.name = "direct append",
     .before = Before::kOnePage,
     .write = Write::kDirect,
     .at = kSecondPage},
    {.name = "direct overwrite",
     .before = Before::kOnePage,
     .write = Write::kDirect},
    {.name = "preallocated within",
     .before = Before::kPreallocatedWithin,
     .write = Write::kPage},
    {.name = "preallocated beyond",
     .before = Before::kPreallocatedBeyond,
     .write = Write::kPage},
    {.name = "clone append",
     .only = "xfs btrfs",
     .before = Before::kCloned,
     .write = Write::kPage,
     .at = kSecondPage},
    {.name = "clone overwrite",
     .only = "xfs btrfs",
     .before = Before::kCloned,
     .write = Write::kPage},
    {.name = "clone overwritten before",
     .only = "xfs btrfs",
     .before = Before::kClonedAndOverwritten,
     .write = Write::kNone,
     .none_refused = true},
    {.name = "compressed append",
     .only = "btrfs",
     .before = Before::kCompressedTwoPages,
     .write = Write::kPage,
     .at = kThirdPage},
    {.name = "compressed overwrite",
     .only = "btrfs",
     .before = Before::kCompressedTwoPages,
     .write = Write::kPage},
    {.name = "nocow append",
     .only = "btrfs",
     .before = Before::kNoCow,
     .write = Write::kPage,
     .at = kSecondPage},
    {.name = "nocow overwrite",
     .only = "btrfs",
     .before = Before::kNoCow,
     .write = Write::kPage},
    {.name = "nocow direct append",
     .only = "btrfs",
     .before = Before::kNoCow,
     .write = Write::kDirect,
     .at = kSecondPage},
    {.name = "compressed inline",
     .only = "btrfs",
     .before = Before::kCompressedEmpty,
     .write = Write::kPage,
     .none_refused = true},
    {.name = "inline",
     .only = "btrfs",
     .before = Before::kEmpty,
     .write = Write::kLittle,
     .none_refused = true},
});

absl::Status WritePage(const FileDescriptor &file, off_t at) {
  alignas(kPage) std::array<char, kPage> page = {};
  page.fill('b');
  return BackingPwrite(file, page.data(), page.size(), at).status();
}

absl::Status SetFlag(const FileDescriptor &file, int flag) {
  return BackingIoctl(file, FS_IOC_SETFLAGS, &flag).status();
}

absl::Status Clone(const FileDescriptor &file, const std::string &path) {
  ASSIGN_OR_RETURN(
      FileDescriptor clone,
      syscalls::open(absl::StrCat(path, ".clone"), O_RDWR | O_CREAT, 0600));
  // A clone, where the filesystem can (fs/read_write.c:vfs_copy_file_range).
  return BackingCopyFileRange(file, 0, clone, 0, kPage, 0).status();
}

// Makes the file `path`.
absl::Status Make(Before before, const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   syscalls::open(path, O_RDWR | O_CREAT | O_EXCL, 0600));
  switch (before) {
    case Before::kEmpty:
      return absl::OkStatus();
    case Before::kOnePage:
      return WritePage(file, 0);
    case Before::kHoleThenPage:
      return WritePage(file, kFarPage);
    case Before::kPreallocatedWithin:
      return BackingFallocate(file, 0, 0, kThirdPage);
    case Before::kPreallocatedBeyond:
      return BackingFallocate(file, FALLOC_FL_KEEP_SIZE, 0, kThirdPage);
    case Before::kCloned:
      RETURN_IF_ERROR(WritePage(file, 0));
      return Clone(file, path);
    case Before::kClonedAndOverwritten: {
      RETURN_IF_ERROR(WritePage(file, 0));
      file = FileDescriptor();
      ASSIGN_OR_RETURN(file, BackingOpenat(DirFd::kCwd, path, O_RDWR));
      RETURN_IF_ERROR(Clone(file, path));
      return WritePage(file, 0);
    }
    case Before::kCompressedEmpty:
      return SetFlag(file, FS_COMPR_FL);
    case Before::kCompressedTwoPages:
      RETURN_IF_ERROR(SetFlag(file, FS_COMPR_FL));
      RETURN_IF_ERROR(WritePage(file, kSecondPage));
      return WritePage(file, 0);
    case Before::kNoCow:
      RETURN_IF_ERROR(SetFlag(file, FS_NOCOW_FL));
      return WritePage(file, 0);
  }
}

// Writes as `shape` says to the file `path`, and has the disk take the data, or
// refuse it: what the program is told.
absl::Status WriteAndPush(const Shape &shape, const std::string &path) {
  int flags = shape.write == Write::kDirect ? O_RDWR | O_DIRECT : O_RDWR;
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, path, flags));
  switch (shape.write) {
    case Write::kNone:
      break;
    case Write::kLittle:
      RETURN_IF_ERROR(
          BackingPwrite(file, kLittle.data(), kLittle.size(), 0).status());
      break;
    case Write::kPage:
    case Write::kDirect:
      RETURN_IF_ERROR(WritePage(file, shape.at));
      break;
    case Write::kMmap: {
      ASSIGN_OR_RETURN(void *page,
                       syscalls::mmap(nullptr, kPage, PROT_READ | PROT_WRITE,
                                      MAP_SHARED, file, shape.at));
      *static_cast<char *>(page) = 'c';
      RETURN_IF_ERROR(syscalls::munmap(page, kPage));
      break;
    }
  }
  if (!shape.none_refused) return BackingFsync(file);
  // (An fsync would write the log too, which stops the filesystem.)
  return BackingSyncFileRange(
      file, 0, 0, SYNC_FILE_RANGE_WRITE | SYNC_FILE_RANGE_WAIT_AFTER);
}

struct Source {
  std::string_view disk;
  std::string_view fstype;
  std::string_view options;
  // The fields that the disk has otherwise than shown, by shape, all of which
  // the filesystem says.
  std::vector<std::string> differing;
  // Those that it does not say. An overwritten clone of xfs's shows the blocks
  // that it keeps for more such writes (fs/xfs/xfs_iops.c:xfs_vn_getattr,
  // i_delayed_blks), unless this was the file's first close with blocks to give
  // back (fs/xfs/xfs_file.c:xfs_file_release). No write has to fail for that.
  std::vector<std::string> not_said;
  // What it answers after a flush that failed (AFailedFlush).
  std::string_view after_a_failed_flush;
};

class FailedDataTest
    : public FailingDiskTest,
      public testing::WithParamInterface<bedrock::NamedInput<Source>> {
 protected:
  FailedDataTest() : FailingDiskTest(std::string(GetParam().input.disk)) {}

  std::string PathOf(const Shape &shape) const {
    return absl::StrCat(mount_point_, "/", shape.name);
  }

  static absl::StatusOr<Shown> Stat(const std::string &path) {
    ASSIGN_OR_RETURN(
        struct statx stx,
        BackingStatx(DirFd::kCwd, path, 0, STATX_BASIC_STATS | STATX_BTIME));
    return Shown{.size = stx.stx_size,
                 .blocks = stx.stx_blocks,
                 .mode = stx.stx_mode,
                 .uid = stx.stx_uid,
                 .gid = stx.stx_gid,
                 .nlink = stx.stx_nlink,
                 .atime = Time(stx.stx_atime.tv_sec, stx.stx_atime.tv_nsec),
                 .mtime = Time(stx.stx_mtime.tv_sec, stx.stx_mtime.tv_nsec),
                 .ctime = Time(stx.stx_ctime.tv_sec, stx.stx_ctime.tv_nsec),
                 .btime = Time(stx.stx_btime.tv_sec, stx.stx_btime.tv_nsec)};
  }

  // What the filesystem says the disk has of `path`, which it shows as `shown`.
  absl::StatusOr<Shown> AskTheDisks(const std::string &path,
                                    Shown shown) const {
    ASSIGN_OR_RETURN(FileDescriptor root,
                     BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY));
    ASSIGN_OR_RETURN(struct stat st, syscalls::stat(path));
    if (GetParam().input.fstype == "xfs") {
      struct xfs_bstat record = {};
      __u64 ino = st.st_ino;
      __s32 count = 0;
      struct xfs_fsop_bulkreq request = xfs_fsop_bulkreq();
      request.lastip = &ino;
      request.icount = 1;
      request.ubuffer = &record;
      request.ocount = &count;
      RETURN_IF_ERROR(
          BackingIoctl(root, XFS_IOC_FSBULKSTAT_SINGLE, &request).status());
      shown.size = static_cast<uint64_t>(record.bs_size);
    }
    if (GetParam().input.fstype == "btrfs") return ItemOf(root, st.st_ino);
    return shown;
  }

 private:
  static absl::StatusOr<Shown> ItemOf(const FileDescriptor &root,
                                      uint64_t ino) {
    struct btrfs_ioctl_search_args args = {};
    args.key.min_objectid = ino;
    args.key.max_objectid = ino;
    args.key.min_type = BTRFS_INODE_ITEM_KEY;
    args.key.max_type = BTRFS_INODE_ITEM_KEY;
    args.key.max_offset = UINT64_MAX;
    args.key.max_transid = UINT64_MAX;
    args.key.nr_items = 1;
    RETURN_IF_ERROR(BackingIoctl(root, BTRFS_IOC_TREE_SEARCH, &args).status());
    if (args.key.nr_items != 1) {
      return InternalErrorBuilder() << "no item of inode " << ino;
    }
    // The item's bytes are little-endian, as every architecture we build for.
    std::array<char, sizeof(struct btrfs_inode_item)> bytes = {};
    std::ranges::copy(
        std::span(args.buf).subspan(sizeof(struct btrfs_ioctl_search_header),
                                    bytes.size()),
        bytes.begin());
    auto item = std::bit_cast<struct btrfs_inode_item>(bytes);
    constexpr uint64_t kSector = 512;
    // btrfs_getattr rounds the bytes up to a block.
    uint64_t blocks = (item.nbytes + kPage - 1) / kPage * (kPage / kSector);
    auto time = [](const struct btrfs_timespec &at) {
      return Time(static_cast<int64_t>(at.sec), at.nsec);
    };
    return Shown{.size = item.size,
                 .blocks = blocks,
                 .mode = item.mode,
                 .uid = item.uid,
                 .gid = item.gid,
                 .nlink = item.nlink,
                 .atime = time(item.atime),
                 .mtime = time(item.mtime),
                 .ctime = time(item.ctime),
                 .btime = time(item.otime)};
  }
};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(FailedDataTest, TheFilesystemKnowsWhatTheDiskHas) {
  const Source &source = GetParam().input;
  // xfs commits its log every so often (fs/xfs/xfs_log.c:xfs_log_worker), which
  // must not meet the disk that fails. Taken at the mount; the largest.
  ASSERT_THAT(
      WriteStringToFile("/proc/sys/fs/xfs/xfssyncd_centisecs", "720000"),
      IsOk());
  ASSERT_THAT(Mount(source.fstype, source.options), IsOk());
  std::vector<Shape> shapes;
  for (const Shape &shape : kShapes) {
    if (shape.only.empty() || absl::StrContains(shape.only, source.fstype)) {
      shapes.push_back(shape);
    }
  }
  std::vector<Shown> asked;
  std::vector<std::string> differing;
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor root,
                         BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY));
    for (const Shape &shape : shapes) {
      ASSERT_THAT(Make(shape.before, PathOf(shape)), IsOk()) << shape.name;
    }
    ASSERT_THAT(BackingSyncfs(root), IsOk());
    ASSERT_THAT(FailWrites(), IsOk());
    for (const Shape &shape : shapes) {
      EXPECT_EQ(Result(WriteAndPush(shape, PathOf(shape))),
                shape.none_refused ? "ok" : "EIO")
          << shape.name;
    }
    ASSERT_THAT(Works(), IsOk());
    EXPECT_THAT(Result(BackingSyncfs(root)), AnyOf("ok", "EIO"));
    ASSERT_THAT(BackingSyncfs(root), IsOk());
    for (const Shape &shape : shapes) {
      ASSERT_OK_AND_ASSIGN(Shown shown, Stat(PathOf(shape)));
      ASSERT_OK_AND_ASSIGN(Shown disk, AskTheDisks(PathOf(shape), shown));
      if (std::string fields = Differing(shown, disk); fields != "nothing") {
        differing.push_back(absl::StrCat(shape.name, ": ", fields));
      }
      asked.push_back(std::move(disk));
    }
  }
  ASSERT_THAT(DropWrites(), IsOk());
  ASSERT_THAT(Unmount(), IsOk());
  ASSERT_THAT(Works(), IsOk());
  ASSERT_THAT(Mount(source.fstype, source.options), IsOk());
  std::vector<std::string> not_said;
  for (size_t i = 0; i < shapes.size(); ++i) {
    ASSERT_OK_AND_ASSIGN(Shown disk, Stat(PathOf(shapes[i])));
    if (std::string fields = Differing(asked[i], disk); fields != "nothing") {
      not_said.push_back(absl::StrCat(shapes[i].name, ": ", fields));
    }
  }
  ASSERT_THAT(Unmount(), IsOk());
  EXPECT_THAT(differing, ElementsAreArray(source.differing));
  EXPECT_THAT(not_said, ElementsAreArray(source.not_said));
}

// A disk that fails one flush and then works has lost what it took before, for
// all that is known. xfs, btrfs and the journal of an ext4 stop for good at
// that. An ext4 without a journal goes on and says it to one caller alone: what
// such a flush loses there, nothing tells a cache that is made later.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(FailedDataTest, AFailedFlush) {
  const Source &source = GetParam().input;
  ASSERT_THAT(Mount(source.fstype, source.options), IsOk());
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor root,
                         BackingOpenat(DirFd::kCwd, mount_point_, O_RDONLY));
    ASSERT_THAT(Mkdir(absl::StrCat(mount_point_, "/before")), IsOk());
    ASSERT_THAT(FailFlushes(), IsOk());
    std::string first = Result(BackingSyncfs(root));
    ASSERT_THAT(Works(), IsOk());
    std::string second = Result(BackingSyncfs(root));
    std::string change = Result(Mkdir(absl::StrCat(mount_point_, "/after")));
    EXPECT_EQ(
        absl::StrCat("syncfs ", first, ", ", second, "; a change ", change),
        source.after_a_failed_flush);
  }
  ASSERT_THAT(Unmount(), IsOk());
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Sources, FailedDataTest,
    testing::Values(
        bedrock::NamedInput<Source>{
            "Ext4WithoutAJournal",
            {"sda", "ext4", "", {}, {}, "syncfs EIO, ok; a change ok"}},
        bedrock::NamedInput<Source>{"Ext4",
                                    {"sdd",
                                     "ext4",
                                     "commit=2147483,noinit_itable",
                                     {},
                                     {},
                                     "syncfs EIO, ok; a change EROFS"}},
        bedrock::NamedInput<Source>{
            "Xfs",
            {"sdb",
             "xfs",
             "",
             {"new: size", "append: size", "preallocated beyond: size",
              "clone append: size"},
             {"clone overwritten before: blocks"},
             "syncfs EIO, EIO; a change EIO"}},
        bedrock::NamedInput<Source>{
            "Btrfs",
            {"sdc",
             "btrfs",
             "commit=3600",
             {"new: size mtime ctime", "append: size mtime ctime",
              "overwrite: mtime ctime", "hole: mtime ctime",
              "direct append: size mtime ctime",
              "direct overwrite: mtime ctime",
              "preallocated within: mtime ctime",
              "preallocated beyond: size mtime ctime",
              "clone append: size mtime ctime", "clone overwrite: mtime ctime",
              "compressed append: size mtime ctime",
              "compressed overwrite: mtime ctime",
              "nocow append: size mtime ctime", "nocow overwrite: mtime ctime",
              "nocow direct append: size mtime ctime"},
             {},
             "syncfs EIO, ok; a change EROFS"}}),
    bedrock::CaseName());

}  // namespace
}  // namespace dcfs
