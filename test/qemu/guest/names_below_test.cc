// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a program sees through a dcfs mount of files that move below a name of
// mountpoints=, or have a link there, and then change natively (formal/
// README.md, "The names below model"): what the kernel had cached of them, for
// good, must be gone. A run with no name set gives out the handles that lead
// below, as an NFS client got them; the next has the name set. To every program
// the name is an empty directory all the while, but for the names of what is
// open.
#include <fcntl.h>
#include <linux/fs.h>  // IWYU pragma: keep (before stdio.h, whose macro counts)
#include <linux/magic.h>
#include <linux/posix_acl.h>
#include <linux/posix_acl_xattr.h>
// include-cleaner looks for RENAME_EXCHANGE in <stdio.h>, not <cstdio>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdio.h>
#include <sys/stat.h>
#include <sys/statfs.h>

#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/flat_hash_map.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/process.h"
#include "dcfs/dcfs_ioctl.h"
#include "dcfs/dcfs_ioctl_request.h"  // IWYU pragma: keep
#include "dcfs/file_handle.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/deployment_checks.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::IsSupersetOf;
using ::testing::Not;
using ::testing::Pair;

constexpr mode_t kModeBits = 07777;

// An access ACL that names `user`, in its xattr form: such a one is no mode.
std::vector<uint8_t> AclNaming(uid_t user) {
  constexpr auto kNoId = static_cast<uint32_t>(ACL_UNDEFINED_ID);
  constexpr uint16_t kRead = ACL_READ;
  constexpr uint16_t kReadWrite = ACL_READ | ACL_WRITE;
  constexpr size_t kEntries = 5;
  struct Acl {
    posix_acl_xattr_header header = {.a_version = POSIX_ACL_XATTR_VERSION};
    std::array<posix_acl_xattr_entry, kEntries> entries = {};
  } acl = {
      .entries = {{{.e_tag = ACL_USER_OBJ, .e_perm = kReadWrite, .e_id = kNoId},
                   {.e_tag = ACL_USER, .e_perm = kRead, .e_id = user},
                   {.e_tag = ACL_GROUP_OBJ, .e_perm = kRead, .e_id = kNoId},
                   {.e_tag = ACL_MASK, .e_perm = kRead, .e_id = kNoId},
                   {.e_tag = ACL_OTHER, .e_perm = kRead, .e_id = kNoId}}}};
  auto bytes = std::bit_cast<std::array<uint8_t, sizeof(Acl)>>(acl);
  return {bytes.begin(), bytes.end()};
}

// SOURCE has "mp" with "x" and "sub", which has the files "x" and "y" and the
// directory "deep"; and "out" with "f", "g", the symlink "link", the FIFO
// "fifo" and "dir". On btrfs "mp" has the subvolume "snap" too.
class NamesBelowMountedTest : public testing::Test {
 protected:
  void SetUp() override {
    std::string name =
        testing::UnitTest::GetInstance()->current_test_info()->name();
    src_ = absl::StrCat(TestTmp(), "/", name);
    mnt_ = absl::StrCat("/mnt/", name);
    db_ = absl::StrCat("/tmp/", name, "-cache/db");
    ASSERT_THAT(Mkdir(mnt_), IsOk());
    ASSERT_THAT(Mkdir(absl::StrCat("/tmp/", name, "-cache")), IsOk());
    for (std::string_view dir : {"", "/mp", "/mp/sub", "/mp/sub/deep",
                                 "/mp/sub/deep/in", "/out", "/out/dir"}) {
      ASSERT_THAT(Mkdir(absl::StrCat(src_, dir)), IsOk());
    }
    for (std::string_view file :
         {"mp/x", "mp/sub/x", "mp/sub/y", "out/f", "out/g"}) {
      ASSERT_THAT(WriteFile(Raw(file), "old"), IsOk());
    }
    ASSERT_THAT(BackingSymlinkat("target", DirFd::kCwd, Raw("out/link")),
                IsOk());
    ASSERT_THAT(BackingMknodat(DirFd::kCwd, Raw("out/fifo"), S_IFIFO | 0644, 0),
                IsOk());
    paths_ = {"mp",       "mp/x",        "mp/sub",
              "mp/sub/x", "mp/sub/deep", "mp/sub/deep/in"};
    ASSERT_OK_AND_ASSIGN(
        FileDescriptor source,
        BackingOpenat(DirFd::kCwd, src_, O_RDONLY | O_DIRECTORY));
    ASSERT_OK_AND_ASSIGN(struct statfs fs, BackingFstatfs(source));
    ASSERT_THAT(source.Close(), IsOk());
    is_ext4_ = std::cmp_equal(fs.f_type, EXT4_SUPER_MAGIC);
    if (std::cmp_equal(fs.f_type, BTRFS_SUPER_MAGIC)) {
      ASSERT_THAT(MakeSubvolume(Raw("mp"), "snap"), IsOk());
      paths_.emplace_back("mp/snap");
    }
    ASSERT_NO_FATAL_FAILURE(Start({}));
    for (const std::string &path : paths_) {
      ASSERT_OK_AND_ASSIGN(FileDescriptor fd,
                           BackingOpenat(DirFd::kCwd, Cached(path), O_PATH));
      ASSERT_OK_AND_ASSIGN(FileHandle handle, FileHandle::FromFd(fd));
      handles_.emplace(path, handle);
    }
    for (std::string_view dir : {"mp", "mp/sub", "out"}) {
      ASSERT_THAT(ListDirectory(Cached(dir)), IsOk());
    }
    ASSERT_NO_FATAL_FAILURE(Start({"mountpoints=mp"}));
    ASSERT_OK_AND_ASSIGN(below_, Open("mp/sub", O_RDONLY | O_DIRECTORY));
  }
  void TearDown() override {
    if (below_.valid()) EXPECT_THAT(below_.Close(), IsOk());
    EXPECT_THAT(mount_->Unmount(), IsOk());
  }

  void Start(std::vector<std::string> flags) {
    if (mount_ != nullptr) {
      ASSERT_THAT(mount_->Unmount(), IsOk());
      mount_.reset();
    }
    flags.emplace_back("stderrthreshold=0");
    // Each daemon's own.
    counters_ = absl::StrCat(db_, "-counters-", ++starts_);
    ASSERT_THAT(CountInto(counters_), IsOk());
    ASSERT_OK_AND_ASSIGN(mount_, StartDcfsMount({.source = src_,
                                                 .mountpoint = mnt_,
                                                 .cache_db = db_,
                                                 .flags = std::move(flags)}));
  }

  std::string Raw(std::string_view path) const {
    return absl::StrCat(src_, "/", path);
  }
  std::string Cached(std::string_view path) const {
    return absl::StrCat(mnt_, "/", path);
  }
  // What `path` was in the run without the name, by its handle.
  absl::StatusOr<FileDescriptor> Open(std::string_view path, int flags) const {
    ASSIGN_OR_RETURN(FileDescriptor root,
                     BackingOpenat(DirFd::kCwd, mnt_, O_RDONLY | O_DIRECTORY));
    return handles_.at(path).OpenOn(root, flags);
  }
  // The kernel keeps nothing of dcfs's any more.
  void ForgetAll() {
    ASSERT_THAT(DropCachesQuiesced(src_), IsOk());
    ASSERT_OK_AND_ASSIGN(pid_t pid, mount_->Running());
    // The root alone, which each open by handle has looked up again and the
    // kernel never forgets (so WaitForForgets, for one look at most, cannot be
    // used).
    ASSERT_THAT(RunCommand({"/test/data/testutil", "waitcount", counters_,
                            "lookup_nodes==1", "--", absl::StrCat(pid)}),
                IsOk());
  }
  // What a program sees of the name: an empty directory, where `held`, a name
  // whose object is open, is found by who asks for it.
  void ExpectEmptyToPrograms(std::string_view when,
                             std::string_view held = "") {
    SCOPED_TRACE(when);
    if (held.empty()) ASSERT_NO_FATAL_FAILURE(ForgetAll());
    EXPECT_THAT(ListDirectory(Cached("mp")), IsOkAndHolds(IsEmpty()));
    for (std::string_view name : {"mp/x", "mp/sub"}) {
      EXPECT_EQ(StatusToErrno(InoOf(Cached(name)).status()),
                name == held ? 0 : ENOENT)
          << name;
    }
    EXPECT_EQ(StatusToErrno(Mkdir(Cached("mp/new"))), EROFS);
  }
  // A path of dcfs's to `name` in "mp/sub".
  std::string Below(std::string_view name) const {
    return absl::StrCat(ProcFdPath(below_), "/", name);
  }

  static absl::Status Rename(const std::string &from, const std::string &to,
                             unsigned int flags = 0) {
    return BackingRenameat2(DirFd::kCwd, from, DirFd::kCwd, to, flags);
  }
  absl::Status Replace(std::string_view raw, std::string_view contents) {
    RETURN_IF_ERROR(WriteFile(Raw("mp/new"), contents));
    return Rename(Raw("mp/new"), Raw(raw));
  }
  absl::Status ChangeMode(std::string_view raw, mode_t mode) {
    return BackingFchmodat(DirFd::kCwd, Raw(raw), mode, 0);
  }
  static absl::StatusOr<ino_t> InoOf(const std::string &path) {
    ASSIGN_OR_RETURN(struct stat st,
                     BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
    return st.st_ino;
  }
  static absl::StatusOr<mode_t> ModeOf(const std::string &path) {
    ASSIGN_OR_RETURN(struct stat st,
                     BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
    return st.st_mode & kModeBits;
  }
  // That dcfs shows `cached` as the backing has `raw`, before and after two
  // native changes of it.
  void ExpectNativeChangesSeen(const std::string &cached,
                               std::string_view raw) {
    SCOPED_TRACE(absl::StrCat(cached, " for ", raw));
    for (mode_t mode : {mode_t{0600}, mode_t{0640}}) {
      ASSERT_THAT(ChangeMode(raw, mode), IsOk());
      EXPECT_THAT(ModeOf(cached), IsOkAndHolds(mode));
    }
    ASSERT_OK_AND_ASSIGN(ino_t ino, InoOf(Raw(raw)));
    EXPECT_THAT(InoOf(cached), IsOkAndHolds(ino));
  }
  absl::StatusOr<Costs> CostsOfRequests(absl::FunctionRef<absl::Status()> fn) {
    ASSIGN_OR_RETURN(pid_t pid, mount_->Running());
    return CostsOf({.counters = counters_, .mount = mnt_, .pid = pid}, fn);
  }

  std::string src_, mnt_, db_, counters_;
  int starts_ = 0;
  bool is_ext4_ = false;
  std::unique_ptr<DaemonMount> absl_nullable mount_;
  std::vector<std::string> paths_;
  absl::flat_hash_map<std::string, FileHandle> handles_;
  FileDescriptor below_;
};

// Every handle opens the object it did, as a bind over the name lets it on the
// native mount: with such a bind, without one, and with none of it cached.
TEST_F(NamesBelowMountedTest, EveryHandleOpensAndTheNameStaysEmpty) {
  ASSERT_THAT(below_.Close(), IsOk());
  auto open_all = [&] {
    for (const std::string &path : paths_) {
      SCOPED_TRACE(path);
      ASSERT_THAT(DropCaches(src_), IsOk());
      ASSERT_OK_AND_ASSIGN(FileDescriptor fd, Open(path, O_PATH));
      if (path == "mp" || path == "mp/snap") continue;  // dcfs's own
      ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(fd));
      EXPECT_THAT(InoOf(Raw(path)), IsOkAndHolds(st.st_ino));
    }
  };
  ExpectEmptyToPrograms("before");
  ASSERT_NO_FATAL_FAILURE(open_all());
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor deep, Open("mp/sub/deep", O_RDONLY));
    ExpectEmptyToPrograms("while one below is open", "mp/sub");
    EXPECT_THAT(ListDirectory(ProcFdPath(deep)),
                IsOkAndHolds(ElementsAre("in")));
  }
  ASSERT_THAT(
      BackingMount(Raw("mp").c_str(), Cached("mp"), nullptr, MS_BIND, nullptr),
      IsOk());
  ASSERT_NO_FATAL_FAILURE(open_all());
  EXPECT_THAT(ListDirectory(Cached("mp")),
              IsOkAndHolds(IsSupersetOf({"sub", "x"})));
  ASSERT_THAT(BackingUmount2(Cached("mp"), 0), IsOk());
  ExpectEmptyToPrograms("after");
}

// As between two filesystems, whose directories one rename cannot move.
TEST_F(NamesBelowMountedTest, ADirectoryDoesNotCross) {
  for (bool exchange : {false, true}) {
    unsigned int flags = exchange ? RENAME_EXCHANGE : 0;
    EXPECT_EQ(StatusToErrno(Rename(Cached("out/dir"), Below("deep"), flags)),
              EXDEV);
    EXPECT_EQ(StatusToErrno(Rename(Below("deep"), Cached("out/dir"), flags)),
              EXDEV);
  }
  EXPECT_THAT(Rename(Below("deep"), Below("deeper")), IsOk());
  EXPECT_THAT(InoOf(Raw("mp/sub/deeper")), IsOk());
}

// The kernel moves a name with what it has cached of it, for good if a reply
// said so before. A native replacement of the file, or a change of it, shows.
TEST_F(NamesBelowMountedTest, ARenamedFileIsReadFromTheBacking) {
  ASSERT_THAT(ModeOf(Cached("out/f")), IsOkAndHolds(0644));
  ASSERT_THAT(ReadFileToString(Cached("out/f")), IsOkAndHolds("old"));
  ASSERT_THAT(Rename(Cached("out/f"), Below("f")), IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectNativeChangesSeen(Below("f"), "mp/sub/f"));
  ASSERT_THAT(Replace("mp/sub/f", "new"), IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectNativeChangesSeen(Below("f"), "mp/sub/f"));
  EXPECT_THAT(ReadFileToString(Below("f")), IsOkAndHolds("new"));
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Raw("mp/sub/f"), 0), IsOk());
  EXPECT_THAT(InoOf(Below("f")), Not(IsOk()));
  EXPECT_THAT(InoOf(Cached("out/f")), Not(IsOk()));
}

TEST_F(NamesBelowMountedTest, ALinkedFileIsReadFromTheBacking) {
  ASSERT_THAT(ModeOf(Cached("out/f")), IsOkAndHolds(0644));
  ASSERT_THAT(
      BackingLinkat(DirFd::kCwd, Cached("out/f"), DirFd::kCwd, Below("f"), 0),
      IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectNativeChangesSeen(Cached("out/f"), "mp/sub/f"));
  ASSERT_NO_FATAL_FAILURE(ExpectNativeChangesSeen(Below("f"), "mp/sub/f"));
}

// Open all the while: its attributes, its ACL and its data.
TEST_F(NamesBelowMountedTest, AnOpenFileShowsNativeChangesOnceItIsBelow) {
  auto acl = [](const std::string &path) {
    return BackingGetxattr(path, "system.posix_acl_access", nullptr, 0);
  };
  EXPECT_THAT(acl(Cached("out/f")), Not(IsOk()));
  ASSERT_OK_AND_ASSIGN(FileDescriptor open,
                       BackingOpenat(DirFd::kCwd, Cached("out/f"), O_RDONLY));
  std::string by_fd = ProcFdPath(open);
  ASSERT_THAT(ReadFileToString(by_fd), IsOkAndHolds("old"));
  ASSERT_THAT(Rename(Cached("out/f"), Below("f")), IsOk());
  ASSERT_THAT(WriteFile(Raw("mp/sub/f"), "longer than it was"), IsOk());
  ASSERT_THAT(BackingSetxattr(Raw("mp/sub/f"), "system.posix_acl_access",
                              AclNaming(kBobUid), 0),
              IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(open));
  EXPECT_EQ(st.st_size, 18);
  EXPECT_THAT(ReadFileToString(by_fd), IsOkAndHolds("longer than it was"));
  EXPECT_THAT(acl(Below("f")), IsOk());
  ASSERT_THAT(BackingRemovexattr(Raw("mp/sub/f"), "system.posix_acl_access"),
              IsOk());
  EXPECT_THAT(acl(Below("f")), Not(IsOk()));
}

// A symlink's target too, though none ever changes: another symlink may be in
// its place.
TEST_F(NamesBelowMountedTest, ARenamedSymlinkIsReadFromTheBacking) {
  ASSERT_THAT(syscalls::readlink(Cached("out/link")), IsOkAndHolds("target"));
  ASSERT_THAT(Rename(Cached("out/link"), Below("link")), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Raw("mp/sub/link"), 0), IsOk());
  ASSERT_THAT(BackingSymlinkat("other", DirFd::kCwd, Raw("mp/sub/link")),
              IsOk());
  EXPECT_THAT(syscalls::readlink(Below("link")), IsOkAndHolds("other"));
}

TEST_F(NamesBelowMountedTest, AnExchangeAcrossIsReadFromTheBacking) {
  ASSERT_THAT(ModeOf(Cached("out/f")), IsOkAndHolds(0644));
  ASSERT_THAT(ModeOf(Below("x")), IsOkAndHolds(0644));
  ASSERT_OK_AND_ASSIGN(ino_t f, InoOf(Raw("out/f")));
  ASSERT_THAT(Rename(Cached("out/f"), Below("x"), RENAME_EXCHANGE), IsOk());
  EXPECT_THAT(InoOf(Below("x")), IsOkAndHolds(f));
  ASSERT_NO_FATAL_FAILURE(ExpectNativeChangesSeen(Below("x"), "mp/sub/x"));
  ASSERT_OK_AND_ASSIGN(ino_t x, InoOf(Raw("out/f")));
  EXPECT_THAT(InoOf(Cached("out/f")), IsOkAndHolds(x));
}

// "g" replaces "f", which has another link below: "f" is still there.
TEST_F(NamesBelowMountedTest, AReplacedFileWithALinkBelowIsReadFromTheBacking) {
  ASSERT_THAT(
      BackingLinkat(DirFd::kCwd, Cached("out/f"), DirFd::kCwd, Below("f"), 0),
      IsOk());
  ASSERT_THAT(ModeOf(Cached("out/f")), IsOkAndHolds(0644));
  ASSERT_THAT(Rename(Cached("out/g"), Cached("out/f")), IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectNativeChangesSeen(Below("f"), "mp/sub/f"));
  // And by a rename from below.
  ASSERT_THAT(Rename(Below("y"), Cached("out/f")), IsOk());
  ASSERT_NO_FATAL_FAILURE(ExpectNativeChangesSeen(Below("f"), "mp/sub/f"));
}

// By its own handle alone, which leads through no directory.
TEST_F(NamesBelowMountedTest, AFileLinkedOutsideByItsHandleIsNotKept) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor x, Open("mp/sub/x", O_RDONLY));
  ASSERT_THAT(BackingLinkat(DirFd::kCwd, ProcFdPath(x), DirFd::kCwd,
                            Cached("out/x"), AT_SYMLINK_FOLLOW),
              IsOk());
  for (std::string_view contents : {"longer than it was", "short"}) {
    ASSERT_THAT(WriteFile(Raw("mp/sub/x"), contents), IsOk());
    ASSERT_OK_AND_ASSIGN(struct stat st, BackingFstat(x));
    EXPECT_EQ(st.st_size, contents.size());
    EXPECT_THAT(ReadFileToString(ProcFdPath(x)), IsOkAndHolds(contents));
    EXPECT_THAT(ReadFileToString(Cached("out/x")), IsOkAndHolds(contents));
  }
}

// Names that are there, that are not, and the listing.
TEST_F(NamesBelowMountedTest, NamesBelowAreNotKept) {
  EXPECT_THAT(InoOf(Below("later")), Not(IsOk()));
  EXPECT_THAT(ListDirectory(Below(".")), IsOkAndHolds(Not(Contains("later"))));
  ASSERT_THAT(WriteFile(Raw("mp/sub/later")), IsOk());
  EXPECT_THAT(InoOf(Below("later")), IsOk());
  EXPECT_THAT(ListDirectory(Below(".")), IsOkAndHolds(Contains("later")));
  ASSERT_THAT(BackingUnlinkat(DirFd::kCwd, Raw("mp/sub/later"), 0), IsOk());
  EXPECT_THAT(InoOf(Below("later")), Not(IsOk()));
  EXPECT_THAT(ListDirectory(Below(".")), IsOkAndHolds(Not(Contains("later"))));
}

// What a move across leaves outside is known: no request of it wakes the disk.
// The one question of the backing is the mount's flags, from memory, which tell
// whether the listing moves the access time (dcfs/backing.cc, SourceStamps).
TEST_F(NamesBelowMountedTest, TheOuterDirectoryIsCachedAfterwards) {
  ASSERT_THAT(ListDirectory(Cached("out")), IsOk());
  ASSERT_THAT(Rename(Below("x"), Cached("out/x")), IsOk());
  ASSERT_THAT(Rename(Cached("out/g"), Below("g")), IsOk());
  ASSERT_OK_AND_ASSIGN(
      Costs costs, CostsOfRequests([&]() -> absl::Status {
        ASSIGN_OR_RETURN(std::vector<std::string> names,
                         ListDirectory(Cached("out")));
        EXPECT_THAT(names, testing::UnorderedElementsAre("dir", "f", "fifo",
                                                         "link", "x"));
        for (const std::string &name : names) {
          RETURN_IF_ERROR(InoOf(Cached(absl::StrCat("out/", name))).status());
        }
        EXPECT_THAT(InoOf(Cached("out/g")), Not(IsOk()));
        return InoOf(Cached("out")).status();
      }));
  EXPECT_THAT(costs, Contains(Pair(std::string(kBackingCalls), 1)));
}

// The marks of a symlink's and a FIFO's first records go with a program's sync,
// though nothing can fsync them. (A regular file's waits for the fsync of
// dcfs's own sync point: formal/writeback.tla, SyncfsLeavesWritten. On ext4
// they all wait for that: backing.cc, SyncBacking.)
TEST_F(NamesBelowMountedTest, ASyncClearsTheMarksOfTheFirstRecords) {
  if (is_ext4_) {
    GTEST_SKIP() << "on ext4 a program's sync clears no mark";
  }
  for (std::string_view name : {"link", "fifo"}) {
    std::string out = Cached(absl::StrCat("out/", name));
    ASSERT_THAT(Rename(out, Below(name)), IsOk());
    ASSERT_THAT(Rename(Below(name), out), IsOk());
    ASSERT_THAT(InoOf(out), IsOk());
  }
  {
    ASSERT_OK_AND_ASSIGN(FileDescriptor f,
                         BackingOpenat(DirFd::kCwd, Cached("out/f"), O_RDONLY));
    ASSERT_THAT(BackingIoctl<kDcfsIocSync>(f).status(), IsOk());
  }
  ASSERT_THAT(below_.Close(), IsOk());
  ASSERT_NO_FATAL_FAILURE(Start({"mountpoints=mp"}));
  ASSERT_OK_AND_ASSIGN(std::string log, mount_->Log());
  EXPECT_THAT(log, HasSubstr("cleanly; 0 dirty entries carried"));
}

// The kernel finds an opened directory's name again, and keeps it: from then on
// whoever the set name's directory lets in finds it by its path, and nobody
// else, as on the backing. A look by another takes it from nobody.
TEST_F(NamesBelowMountedTest, AnOpenedNameIsFoundByWhomItsDirectoryLetsIn) {
  constexpr gid_t kGroup = 2000;
  Identity stranger = {.uid = kAliceUid, .gid = kAliceGid, .groups = {}};
  Identity member = {.uid = kBobUid, .gid = kBobGid, .groups = {kGroup}};
  ASSERT_THAT(BackingFchownat(DirFd::kCwd, Raw("mp"), 0, kGroup, 0), IsOk());
  ASSERT_THAT(ChangeMode("mp", 0750), IsOk());
  ASSERT_THAT(below_.Close(), IsOk());
  // The kernel may ask for the name before it says that it forgot it.
  ASSERT_NO_FATAL_FAILURE(ForgetAll());
  auto look = [&](std::string_view path, const Identity &as) {
    return StatusToErrno(InChild(
                             [&]() -> absl::StatusOr<std::string> {
                               RETURN_IF_ERROR(InoOf(Cached(path)).status());
                               return "";
                             },
                             as)
                             .status());
  };
  EXPECT_EQ(look("mp/sub", member), ENOENT);
  EXPECT_EQ(look("mp/sub", stranger), EACCES);
  ASSERT_OK_AND_ASSIGN(FileDescriptor sub, Open("mp/sub", O_RDONLY));
  EXPECT_EQ(look("mp/sub", member), 0);
  EXPECT_EQ(look("mp/sub", stranger), EACCES);
  EXPECT_EQ(look("mp/x", member), ENOENT);
  EXPECT_THAT(ListDirectory(Cached("mp")), IsOkAndHolds(IsEmpty()));
  EXPECT_THAT(syscalls::readlink(ProcFdPath(sub)),
              IsOkAndHolds(Cached("mp/sub")));
  EXPECT_THAT(InChild(
                  [&]() -> absl::StatusOr<std::string> {
                    RETURN_IF_ERROR(syscalls::fchdir(sub));
                    return syscalls::getcwd();
                  },
                  member),
              IsOkAndHolds(Cached("mp/sub")));
  EXPECT_THAT(ListDirectory(ProcFdPath(sub)), IsOkAndHolds(Contains("x")));
}

}  // namespace
}  // namespace dcfs
