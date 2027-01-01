// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The stand-ins of the calls on names (tools/kernel_proof/name_calls.h), which
// proofs of dcfs take for the kernel, are proved on ramfs alone. Here every
// small case of them, and RENAME_WHITEOUT, which ramfs does not have, is done
// natively on ext4, xfs and btrfs: the answer is the stand-in's, and so is what
// is left (Compare). No dcfs is mounted. Two things differ (Linux v6.18):
// - btrfs says of every directory that it has one link (fs/btrfs/inode.c), or
//   none once it is removed, so that is what is expected there;
// - xfs refuses to replace a full directory with EEXIST (full_target_errno).
// The same disks say what an ftruncate(2) does there that changes no size.
#include <fcntl.h>
// include-cleaner looks for RENAME_* in <stdio.h>, not <cstdio>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <stdio.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/guest.h"
#include "tools/kernel_proof/name_calls.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

constexpr mode_t kFileMode = 0644;
constexpr mode_t kDirMode = 0755;
// What O_TMPFILE has besides O_DIRECTORY.
constexpr int kTmpfileBit = O_TMPFILE & ~O_DIRECTORY;

// How the directories of the two names lie to each other.
enum class Layout : uint8_t {
  kOneDirectory,
  kTwoDirectories,
  // The second name is in the directory that the first one holds.
  kSecondInFirst,
  kFirstInSecond,
  // As kTwoDirectories, but the second name's is removed, though still open.
  kSecondRemoved,
  kFirstRemoved,
  // As kOneDirectory, but the first name's object is removed, though still
  // open.
  kObjectRemoved,
};

enum class Holds : uint8_t {
  kNothing,
  kFile,
  kSymlink,
  kEmptyDirectory,
  kFullDirectory,
  // The other name's object, which has two names then.
  kTheOther,
};
constexpr std::array kHoldsOfOne = {Holds::kNothing, Holds::kFile,
                                    Holds::kSymlink, Holds::kEmptyDirectory,
                                    Holds::kFullDirectory};

struct Start {
  Layout layout;
  Holds first;
  Holds second;
};

enum class Call : uint8_t { kRename, kLink, kMake, kCreate, kUnlink };

struct Arguments {
  Call call;
  // The name that the call changes, or renames the first one to.
  size_t to;
  uint32_t flags;
  NamedKind kind;
};

constexpr size_t kFirst = 0;
constexpr size_t kSecond = 1;
constexpr std::array<std::string_view, kTreeNames> kNames = {"a", "b"};
// What a full directory has in it.
constexpr std::string_view kInside = "x";

// The places of the objects in a NameTree. In kOneDirectory the first
// directory is both names'.
constexpr size_t kFirstDirectory = 1;
constexpr size_t kSecondDirectory = 2;
constexpr size_t kFirstObject = 3;
constexpr size_t kSecondObject = 4;

bool IsDirectory(Holds holds) {
  return holds == Holds::kEmptyDirectory || holds == Holds::kFullDirectory;
}

NamedKind KindOf(Holds holds) {
  if (IsDirectory(holds)) return NamedKind::kDirectory;
  return holds == Holds::kSymlink ? NamedKind::kSymlink : NamedKind::kFile;
}

mode_t TypeOf(NamedKind kind) {
  switch (kind) {
    case NamedKind::kFile:
      return S_IFREG;
    case NamedKind::kDirectory:
      return S_IFDIR;
    case NamedKind::kSymlink:
      return S_IFLNK;
    case NamedKind::kWhiteout:
      return S_IFCHR;
  }
}

absl::StatusOr<FileDescriptor> Open(const FileDescriptor &directory,
                                    std::string_view name) {
  return BackingOpenat(directory, name, O_PATH | O_NOFOLLOW);
}

absl::Status Make(const FileDescriptor &directory, std::string_view name,
                  NamedKind kind) {
  if (kind == NamedKind::kDirectory) {
    return BackingMkdirat(directory, name, kDirMode);
  }
  if (kind == NamedKind::kSymlink) {
    return BackingSymlinkat("nowhere", directory, name);
  }
  return BackingMknodat(directory, name, S_IFREG | kFileMode, 0);
}

// What the name in the directory holds: nothing if there is no such name.
absl::StatusOr<std::optional<struct stat>> At(const FileDescriptor &directory,
                                              std::string_view name) {
  absl::StatusOr<struct stat> found =
      BackingFstatat(directory, name, AT_SYMLINK_NOFOLLOW);
  if (found.ok()) return *found;
  if (absl::IsNotFound(found.status())) return std::nullopt;
  return found.status();
}

absl::StatusOr<uint32_t> NamesIn(const FileDescriptor &directory) {
  uint32_t names = 0;
  for (std::string_view name : {kNames[kFirst], kNames[kSecond], kInside}) {
    ASSIGN_OR_RETURN(std::optional<struct stat> held, At(directory, name));
    if (held.has_value()) ++names;
  }
  return names;
}

// The stand-ins' state, and of each of its objects a descriptor, which keeps
// its inode number its own.
class World {
 public:
  World(FileDescriptor root, bool directories_have_links,
        int64_t full_target_errno)
      : root_(std::move(root)),
        directories_have_links_(directories_have_links) {
    tree_.makes_whiteouts = true;
    tree_.full_target_errno = full_target_errno;
    tree_.opens_direct = true;
  }

  absl::Status Begin(const Start &start) {
    RETURN_IF_ERROR(MakeDirectory(kFirstDirectory, "p"));
    tree_.directory = {kFirstDirectory, kFirstDirectory};
    switch (start.layout) {
      case Layout::kOneDirectory:
        break;
      case Layout::kTwoDirectories:
        RETURN_IF_ERROR(MakeDirectory(kSecondDirectory, "q"));
        tree_.directory[kSecond] = kSecondDirectory;
        break;
      case Layout::kSecondInFirst:
        tree_.directory[kSecond] = kFirstObject;
        break;
      case Layout::kFirstInSecond:
        RETURN_IF_ERROR(Fill(kSecond, kSecondObject, start.second));
        tree_.directory[kFirst] = kSecondObject;
        return Fill(kFirst, kFirstObject, start.first);
      case Layout::kSecondRemoved:
        RETURN_IF_ERROR(MakeDirectory(kSecondDirectory, "q"));
        tree_.directory[kSecond] = kSecondDirectory;
        RETURN_IF_ERROR(BackingUnlinkat(root_, "q", AT_REMOVEDIR));
        tree_.objects[kSecondDirectory].links = 0;
        break;
      case Layout::kFirstRemoved:
        RETURN_IF_ERROR(MakeDirectory(kSecondDirectory, "q"));
        tree_.directory[kSecond] = kSecondDirectory;
        RETURN_IF_ERROR(BackingUnlinkat(root_, "p", AT_REMOVEDIR));
        tree_.objects[kFirstDirectory].links = 0;
        break;
      case Layout::kObjectRemoved:
        RETURN_IF_ERROR(Fill(kFirst, kFirstObject, start.first));
        RETURN_IF_ERROR(RemoveFirst(IsDirectory(start.first)));
        return Fill(kSecond, kSecondObject, start.second);
    }
    RETURN_IF_ERROR(Fill(kFirst, kFirstObject, start.first));
    return Fill(kSecond, kSecondObject, start.second);
  }

  // In place of a descriptor, the place of the object that it is open on.
  absl::StatusOr<int64_t> OfTheKernel(const Arguments &with) const {
    const FileDescriptor &to = DirectoryOf(with.to);
    std::string_view name = kNames[with.to];
    switch (with.call) {
      case Call::kRename:
        return Answer(BackingRenameat2(DirectoryOf(kFirst), kNames[kFirst], to,
                                       name, with.flags));
      case Call::kLink:
        return Answer(
            BackingLinkat(objects_[kFirstObject], "", to, name, AT_EMPTY_PATH));
      case Call::kMake:
        return Answer(Make(to, name, with.kind));
      case Call::kCreate: {
        absl::StatusOr<FileDescriptor> opened =
            BackingOpenat(to, name, static_cast<int>(with.flags), kFileMode);
        if (!opened.ok()) return Answer(opened.status());
        ASSIGN_OR_RETURN(struct stat is, BackingFstat(*opened));
        ASSIGN_OR_RETURN(size_t place, PlaceOf(is.st_ino));
        return static_cast<int64_t>(place);
      }
      case Call::kUnlink:
        return Answer(BackingUnlinkat(to, name, static_cast<int>(with.flags)));
    }
  }

  int64_t OfTheStandIn(const Arguments &with) {
    switch (with.call) {
      case Call::kRename:
        return KernelRenameAt(tree_, kFirst, with.to, with.flags, 0);
      case Call::kLink:
        return KernelLinkAt(tree_, kFirstObject, with.to, 0);
      case Call::kMake:
        return KernelMakeAt(tree_, with.to, with.kind, 0);
      case Call::kCreate:
        return KernelCreateAt(tree_, with.to, with.flags, 0);
      case Call::kUnlink:
        return KernelUnlinkAt(tree_, with.to, with.flags, 0);
    }
  }

  // "same", or how the disk differs from the tree.
  absl::StatusOr<std::string> Compare() const {
    std::string differs;
    for (size_t place = kNothing + 1; place < kMadeObject; ++place) {
      if (!objects_[place].valid()) continue;
      ASSIGN_OR_RETURN(std::string object, CompareObject(place));
      absl::StrAppend(&differs, object);
    }
    for (size_t name = 0; name < kTreeNames; ++name) {
      ASSIGN_OR_RETURN(std::string held, CompareName(name));
      absl::StrAppend(&differs, held);
    }
    return differs.empty() ? "same" : differs;
  }

  // Whether the stand-in is for the call: a link needs an object, and a symlink
  // is not followed (KernelCreateAt).
  bool IsFor(const Arguments &with) const {
    if (with.call == Call::kLink) return objects_[kFirstObject].valid();
    if (with.call != Call::kCreate) return true;
    return tree_.objects[tree_.holds[with.to]].kind != NamedKind::kSymlink ||
           (with.flags & (O_EXCL | O_NOFOLLOW)) != 0;
  }

 private:
  static int64_t Answer(const absl::Status &status) {
    return status.ok() ? 0 : -int64_t{StatusToErrno(status)};
  }

  const FileDescriptor &DirectoryOf(size_t name) const {
    return objects_[tree_.directory[name]];
  }

  absl::Status MakeDirectory(size_t place, std::string_view name) {
    RETURN_IF_ERROR(Make(root_, name, NamedKind::kDirectory));
    tree_.objects[place] = {
        .kind = NamedKind::kDirectory, .links = 2, .names = 0};
    ASSIGN_OR_RETURN(objects_[place], Open(root_, name));
    return absl::OkStatus();
  }

  // Makes what the name holds, on the disk and in the tree, at `place`.
  absl::Status Fill(size_t name, size_t place, Holds holds) {
    if (holds == Holds::kNothing) return absl::OkStatus();
    const FileDescriptor &directory = DirectoryOf(name);
    NamedObject &parent = tree_.objects[tree_.directory[name]];
    ++parent.names;
    if (holds == Holds::kTheOther) {
      size_t other = tree_.holds[kFirst];
      ++tree_.objects[other].links;
      tree_.holds[name] = other;
      return BackingLinkat(objects_[other], "", directory, kNames[name],
                           AT_EMPTY_PATH);
    }
    RETURN_IF_ERROR(Make(directory, kNames[name], KindOf(holds)));
    ASSIGN_OR_RETURN(objects_[place], Open(directory, kNames[name]));
    tree_.holds[name] = place;
    tree_.objects[place] = {.kind = KindOf(holds), .links = 1, .names = 0};
    if (!IsDirectory(holds)) return absl::OkStatus();
    ++tree_.objects[place].links;
    ++parent.links;
    if (holds == Holds::kEmptyDirectory) return absl::OkStatus();
    tree_.objects[place].names = 1;
    return Make(objects_[place], kInside, NamedKind::kFile);
  }

  // The first name's object goes, and stays open.
  absl::Status RemoveFirst(bool is_directory) {
    NamedObject &parent = tree_.objects[kFirstDirectory];
    tree_.holds[kFirst] = kNothing;
    tree_.objects[kFirstObject].links = 0;
    --parent.names;
    if (is_directory) --parent.links;
    return BackingUnlinkat(objects_[kFirstDirectory], kNames[kFirst],
                           is_directory ? AT_REMOVEDIR : 0);
  }

  std::string CompareStat(std::string_view what, const struct stat &is,
                          const NamedObject &as) const {
    std::string differs;
    if ((is.st_mode & S_IFMT) != TypeOf(as.kind)) {
      absl::StrAppend(&differs, what, " is of mode ", is.st_mode, "; ");
    }
    if (as.kind == NamedKind::kWhiteout && is.st_rdev != 0) {
      absl::StrAppend(&differs, what, " is device ", is.st_rdev, "; ");
    }
    bool counted = as.kind != NamedKind::kDirectory || directories_have_links_;
    uint32_t links = counted || as.links == 0 ? as.links : 1;
    if (is.st_nlink != links) {
      absl::StrAppend(&differs, what, " has ", is.st_nlink, " links, not ",
                      links, "; ");
    }
    return differs;
  }

  absl::StatusOr<std::string> CompareObject(size_t place) const {
    const NamedObject &as = tree_.objects[place];
    std::string what = absl::StrCat("object ", place);
    ASSIGN_OR_RETURN(struct stat is, BackingFstat(objects_[place]));
    std::string differs = CompareStat(what, is, as);
    if (as.kind != NamedKind::kDirectory) return differs;
    ASSIGN_OR_RETURN(uint32_t names, NamesIn(objects_[place]));
    if (names != as.names) {
      absl::StrAppend(&differs, what, " has ", names, " names, not ", as.names,
                      "; ");
    }
    return differs;
  }

  // The place of the object with this inode number, or kMadeObject if it is
  // none that was there at the start.
  absl::StatusOr<size_t> PlaceOf(ino_t inode) const {
    for (size_t place = kNothing + 1; place < kMadeObject; ++place) {
      if (!objects_[place].valid()) continue;
      ASSIGN_OR_RETURN(struct stat object, BackingFstat(objects_[place]));
      if (object.st_ino == inode) return place;
    }
    return kMadeObject;
  }

  absl::StatusOr<std::string> CompareName(size_t name) const {
    ASSIGN_OR_RETURN(std::optional<struct stat> held,
                     At(DirectoryOf(name), kNames[name]));
    size_t holds = kNothing;
    if (held.has_value()) {
      ASSIGN_OR_RETURN(holds, PlaceOf(held->st_ino));
    }
    size_t as = tree_.holds[name];
    if (holds != as) {
      return absl::StrCat(kNames[name], " holds object ", holds, ", not ", as,
                          "; ");
    }
    if (!held.has_value() || holds != kMadeObject) return "";
    return CompareStat("what was made", *held, tree_.objects[kMadeObject]);
  }

  FileDescriptor root_;
  bool directories_have_links_;
  NameTree tree_ = {};
  std::array<FileDescriptor, kNamedObjects> objects_;
};

std::vector<Start> EveryStart() {
  std::vector<Start> starts;
  for (Holds first : kHoldsOfOne) {
    for (Layout layout : {Layout::kOneDirectory, Layout::kTwoDirectories}) {
      for (Holds second : kHoldsOfOne) {
        starts.push_back({.layout = layout, .first = first, .second = second});
      }
      if (first == Holds::kFile || first == Holds::kSymlink) {
        starts.push_back(
            {.layout = layout, .first = first, .second = Holds::kTheOther});
      }
    }
    starts.push_back({.layout = Layout::kSecondInFirst,
                      .first = Holds::kEmptyDirectory,
                      .second = first});
    starts.push_back({.layout = Layout::kFirstInSecond,
                      .first = first,
                      .second = Holds::kEmptyDirectory});
    starts.push_back({.layout = Layout::kSecondRemoved,
                      .first = first,
                      .second = Holds::kNothing});
    starts.push_back({.layout = Layout::kFirstRemoved,
                      .first = Holds::kNothing,
                      .second = first});
    if (first != Holds::kNothing && first != Holds::kFullDirectory) {
      starts.push_back({.layout = Layout::kObjectRemoved,
                        .first = first,
                        .second = Holds::kNothing});
    }
  }
  return starts;
}

// Each set of the flags that the kernel's code decides by, for a file that is
// read and written, and each other access mode: 3 is one too, with neither.
void AddCreates(std::vector<Arguments> &calls) {
  constexpr std::array kDeciding = {O_EXCL,   O_NOFOLLOW,  O_TRUNC,
                                    O_DIRECT, O_DIRECTORY, kTmpfileBit};
  Arguments create = {.call = Call::kCreate,
                      .to = kSecond,
                      .flags = O_CREAT,
                      .kind = NamedKind::kFile};
  for (uint32_t set = 0; set < 1U << kDeciding.size(); ++set) {
    create.flags = O_CREAT | O_RDWR;
    for (size_t bit = 0; bit < kDeciding.size(); ++bit) {
      if ((set >> bit & 1) == 0) continue;
      create.flags |= static_cast<uint32_t>(kDeciding[bit]);
    }
    calls.push_back(create);
  }
  for (uint32_t access : {0U, uint32_t{O_WRONLY}, uint32_t{O_ACCMODE}}) {
    create.flags = O_CREAT | access;
    calls.push_back(create);
  }
}

std::vector<Arguments> EveryCall() {
  // Each set of the three flags that renameat2 knows, and one that it does not.
  constexpr uint32_t kUnknownRenameFlag = RENAME_WHITEOUT << 1;
  std::vector<Arguments> calls;
  for (size_t to : {kSecond, kFirst}) {
    for (uint32_t flags = 0; flags <= kUnknownRenameFlag; ++flags) {
      calls.push_back({.call = Call::kRename,
                       .to = to,
                       .flags = flags,
                       .kind = NamedKind::kFile});
    }
  }
  calls.push_back({.call = Call::kLink,
                   .to = kSecond,
                   .flags = 0,
                   .kind = NamedKind::kFile});
  for (NamedKind kind :
       {NamedKind::kFile, NamedKind::kDirectory, NamedKind::kSymlink}) {
    calls.push_back(
        {.call = Call::kMake, .to = kSecond, .flags = 0, .kind = kind});
  }
  AddCreates(calls);
  for (uint32_t flags : {0U, uint32_t{AT_REMOVEDIR}, uint32_t{AT_EMPTY_PATH}}) {
    calls.push_back({.call = Call::kUnlink,
                     .to = kSecond,
                     .flags = flags,
                     .kind = NamedKind::kFile});
  }
  return calls;
}

// A disk by its LUN: the kernel's own names differ from boot to boot.
struct Disk {
  std::string device;
  std::string fstype;
  bool directories_have_links;
  int64_t full_target_errno;
};

class NameCallsFactsTest : public testing::TestWithParam<Disk> {
 protected:
  void SetUp() override {
    mount_point_ = absl::StrCat(TestTmp(), "/", GetParam().fstype);
    ASSERT_THAT(Mkdir(mount_point_), IsOk());
    ASSERT_THAT(BackingMount(GetParam().device.c_str(), mount_point_,
                             GetParam().fstype.c_str(), 0, ""),
                IsOk());
    mounted_ = true;
  }
  void TearDown() override {
    if (!mounted_) return;
    EXPECT_THAT(BackingUmount2(mount_point_, 0), IsOk());
    EXPECT_THAT(BackingUnlinkat(DirFd::kCwd, mount_point_, AT_REMOVEDIR),
                IsOk());
  }

  // One call from one start, in a directory of its own.
  void Check(const Start &start, const Arguments &with, int number) {
    std::string root = absl::StrCat(mount_point_, "/", number);
    ASSERT_THAT(Mkdir(root), IsOk());
    absl::StatusOr<FileDescriptor> fd =
        BackingOpenat(DirFd::kCwd, root, O_PATH);
    ASSERT_THAT(fd, IsOk());
    World world(*std::move(fd), GetParam().directories_have_links,
                GetParam().full_target_errno);
    ASSERT_THAT(world.Begin(start), IsOk());
    ASSERT_THAT(world.Compare(), IsOkAndHolds("same")) << "at the start";
    if (!world.IsFor(with)) return;
    absl::StatusOr<int64_t> answer = world.OfTheKernel(with);
    EXPECT_THAT(answer, IsOkAndHolds(world.OfTheStandIn(with)));
    EXPECT_THAT(world.Compare(), IsOkAndHolds("same"));
    if (answer.ok() && *answer >= 0) ++done_;
  }

  // How many calls were done, and not refused.
  int done_ = 0;
  std::string mount_point_;

 private:
  bool mounted_ = false;
};

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(EachFilesystem, NameCallsFactsTest,
                         testing::Values(Disk{.device = "/dev/dcfs-scsi/sda",
                                              .fstype = "ext4",
                                              .directories_have_links = true,
                                              .full_target_errno = ENOTEMPTY},
                                         Disk{.device = "/dev/dcfs-scsi/sdb",
                                              .fstype = "xfs",
                                              .directories_have_links = true,
                                              .full_target_errno = EEXIST},
                                         Disk{.device = "/dev/dcfs-scsi/sdc",
                                              .fstype = "btrfs",
                                              .directories_have_links = false,
                                              .full_target_errno = ENOTEMPTY}),
                         [](const testing::TestParamInfo<Disk> &param) {
                           return param.param.fstype;
                         });

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(NameCallsFactsTest, EachCallDoesWhatItsStandInDoes) {
  int number = 0;
  for (const Start &start : EveryStart()) {
    // A create has one name, so what the other holds is all the same to it.
    bool creates =
        start.first == Holds::kNothing || start.second == Holds::kTheOther;
    for (const Arguments &with : EveryCall()) {
      if (with.call == Call::kCreate && !creates) continue;
      SCOPED_TRACE(absl::StrCat(
          "layout ", static_cast<int>(start.layout), ", first holds ",
          static_cast<int>(start.first), ", second holds ",
          static_cast<int>(start.second), ", call ",
          static_cast<int>(with.call), ", to ", with.to, ", flags ", with.flags,
          ", kind ", static_cast<uint32_t>(with.kind)));
      Check(start, with, number++);
      if (HasFatalFailure()) return;
    }
  }
  // So many of them are done, on each file system, and the rest refused.
  constexpr int kDone = 473;
  EXPECT_EQ(done_, kDone);
}

// An ftruncate(2) asks for the times too (fs/open.c:do_ftruncate's
// ATTR_MTIME), so xfs and btrfs, which leave them at a truncate(2) like this,
// set them (fs/xfs/xfs_iops.c:xfs_setattr_size, fs/btrfs/inode.c:btrfs_setsize,
// Linux v6.18).
// No proof: tried none, as the claim is what the built file systems do, whose
// code neither crux-llvm (tools/kernel_proof has ramfs alone) nor TLA+ runs.
// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(NameCallsFactsTest, AnFtruncateToTheSizeThatAFileHasSetsItsMtime) {
  constexpr off_t kSize = 3;
  constexpr struct timespec kPast[] = {{.tv_sec = 1, .tv_nsec = 0},
                                       {.tv_sec = 1, .tv_nsec = 0}};
  absl::StatusOr<FileDescriptor> file =
      BackingOpenat(DirFd::kCwd, absl::StrCat(mount_point_, "/sized"),
                    O_CREAT | O_RDWR, kFileMode);
  ASSERT_THAT(file, IsOk());
  for (off_t size : {kSize, off_t{0}}) {
    SCOPED_TRACE(size);
    ASSERT_THAT(BackingFtruncate(*file, size), IsOk());
    ASSERT_THAT(BackingFutimens(*file, kPast), IsOk());
    EXPECT_THAT(BackingFtruncate(*file, size), IsOk());
    absl::StatusOr<struct stat> now = BackingFstat(*file);
    ASSERT_THAT(now, IsOk());
    EXPECT_EQ(now->st_size, size);
    EXPECT_GT(now->st_mtim.tv_sec, 1);
    EXPECT_EQ(now->st_atim.tv_sec, 1);
  }
}

}  // namespace
}  // namespace dcfs
