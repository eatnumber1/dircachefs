// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The differential oracle of
// docs/plan/notes/p6-rename-tests-design-2026-10-31.md section 4 (T1): each
// case builds one fixture twice, in a new directory of the dcfs mount and in a
// new directory of the backing filesystem that dcfs has never been asked
// about, runs the same renameat2(2) on both, and requires the same errno, the
// same names (type, mode, link count, size, owner, which object each name is,
// the listing of every directory) and, with the caches dropped, the same answer
// from dcfs again with no read of the backing device caused by dcfs or this
// test (the cost cgroup's read requests, not the device's own counter, which
// anything in the guest moves): what dcfs recorded after success or re-resolved
// after failure is what the backing holds (RenameObservedAtomic's shape half
// and RenameErrorAtomic in formal/dcfs.tla). Inode numbers differ between the
// trees, so objects are compared as the relation "this name names what that
// name named".

#include <fcntl.h>
#include <linux/magic.h>
#include <linux/quota.h>
// include-cleaner looks for RENAME_* in <stdio.h>, not <cstdio>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros' header
#include <stdio.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/stat.h>
#include <sys/statfs.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/coarse_clock.h"
#include "test/qemu/guest/daemon_costs.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;

// guest/init made the mount point and the directory of the cache database.
constexpr std::string_view kMnt = "/mnt";

// The test's disk is vdb (BUILD.bazel).
constexpr std::string_view kDevice = "vdb";

// NAME_MAX of the three backing filesystems (limits.h); ENAMETOOLONG is the
// answer for one byte more.
constexpr size_t kNameMax = 255;

// The backing directory dcfs serves, and beside it the directory it never
// sees: the twin's cases run on the same disk, so on the same filesystem.
const std::string &Src() {
  static const absl::NoDestructor<std::string> kSrc(
      absl::StrCat(TestTmp(), "/src"));
  return *kSrc;
}
const std::string &Twin() {
  static const absl::NoDestructor<std::string> kTwin(
      absl::StrCat(TestTmp(), "/twin"));
  return *kTwin;
}
// Where a case's tree is bound read-only (EROFS), one per side.
std::string ReadOnlyMount(std::string_view side) {
  return absl::StrCat(TestTmp(), "/ro_", side);
}

std::string Path(std::string_view dir, std::string_view name) {
  return absl::StrCat(dir, "/", name);
}

// "ok", or the errno's name.
std::string Outcome(const absl::Status &status) {
  if (status.ok()) return "ok";
  return ErrnoToErrorName(StatusToErrno(status));
}

Identity Alice() {
  return {
      .uid = kAliceUid, .gid = kAliceGid, .groups = {kAliceGid, kSharedGroup}};
}
Identity Bob() { return {.uid = kBobUid, .gid = kBobGid, .groups = {kBobGid}}; }

// kSpace: no block is free. kQuota: alice is over her hard limit of blocks.
enum class Scarce { kNothing, kSpace, kQuota };

// One step of a fixture, in the order given. kFullDir: a directory of files
// that one more name of kNameMax bytes makes take another block.
struct Item {
  enum class Kind {
    kFile,
    kDir,
    kFullDir,
    kSymlink,
    kHardlink,
    kChmod,
    kChown
  };
  Kind kind;
  std::string path;
  std::string arg = {};  // a symlink's target, or the path a hard link joins
  mode_t mode = 0;
  uid_t uid = 0;
  gid_t gid = 0;
};
Item File(std::string path) {
  return {.kind = Item::Kind::kFile, .path = std::move(path)};
}
Item Dir(std::string path) {
  return {.kind = Item::Kind::kDir, .path = std::move(path)};
}
Item FullDir(std::string path) {
  return {.kind = Item::Kind::kFullDir, .path = std::move(path)};
}
Item Symlink(std::string path, std::string target) {
  return {.kind = Item::Kind::kSymlink,
          .path = std::move(path),
          .arg = std::move(target)};
}
Item Hardlink(std::string path, std::string target) {
  return {.kind = Item::Kind::kHardlink,
          .path = std::move(path),
          .arg = std::move(target)};
}
Item Chmod(std::string path, mode_t mode) {
  return {.kind = Item::Kind::kChmod, .path = std::move(path), .mode = mode};
}
Item Chown(std::string path, uid_t uid, gid_t gid) {
  return {.kind = Item::Kind::kChown,
          .path = std::move(path),
          .uid = uid,
          .gid = gid};
}

struct Case {
  std::string name = {};
  std::vector<Item> fixture = {};
  std::string old_path;  // relative to the case's directory
  std::string new_path;
  unsigned int flags = 0;
  std::optional<Identity> caller = std::nullopt;  // root if empty
  bool read_only = false;  // the call goes through a read-only bind
  // Check that the fixture reaches its named outcome; the twin, not this list,
  // remains the oracle for dcfs.
  std::vector<std::string> errnos = {"ok"};
  // Names observed beyond the fixture's and the call's, such as `..` and the
  // children of a moved directory.
  std::vector<std::string> extra_names = {};
  // What the backing filesystem is out of during the two calls.
  Scarce scarce = Scarce::kNothing;
};

std::string LongName() {
  std::string name(kNameMax + 1, 'n');
  return name;
}

// Modes of the fixtures: a directory nobody may write, and one everybody may
// write with the sticky bit (inode(7)).
constexpr mode_t kNobodyWrites = 0555;
constexpr mode_t kSticky = 01777;
// An owner-writable, group-readable regular file (inode(7)); unlike the
// default fixture mode, this detects losing permissions during the move.
constexpr mode_t kOwnerWritesGroupReads = 0640;

bool BackingIs(int64_t magic) {
  absl::StatusOr<struct statfs> backing = syscalls::statfs(Src());
  EXPECT_THAT(backing, IsOk());
  return backing.ok() && backing->f_type == magic;
}
bool OnBtrfs() { return BackingIs(BTRFS_SUPER_MAGIC); }

// The errnos of a rename that needs no new block on a full filesystem. xfs may
// refuse one all the same (measured: a replacement and an exchange, on some
// runs): the twin says.
std::vector<std::string> NeedsNoBlock() {
  if (BackingIs(XFS_SUPER_MAGIC)) return {"ok", "ENOSPC"};
  return {"ok"};
}

std::vector<Case> Cases() {
  return {
      // The move shapes of RenameObservedAtomic. Observe lists each parent
      // before and after, and checks the cached subtree and '..'.
      {.name = "file_free",
       .fixture = {File("a")},
       .old_path = "a",
       .new_path = "b"},
      {.name = "file_replace",
       .fixture = {File("a"), File("longer")},
       .old_path = "a",
       .new_path = "longer"},
      {.name = "dir_free",
       .fixture = {Dir("a"), File("a/child")},
       .old_path = "a",
       .new_path = "b",
       .extra_names = {"a/..", "b/child", "b/.."}},
      {.name = "dir_replace_empty",
       .fixture = {Dir("a"), File("a/child"), Dir("b")},
       .old_path = "a",
       .new_path = "b",
       .extra_names = {"a/..", "b/child", "b/.."}},
      {.name = "dir_across_parents",
       .fixture = {Dir("p"), Dir("q"), Dir("p/a"), File("p/a/child")},
       .old_path = "p/a",
       .new_path = "q/b",
       .extra_names = {"p/a/..", "q/b/child", "q/b/.."}},
      {.name = "symlink_free",
       .fixture = {File("target"), Symlink("a", "target")},
       .old_path = "a",
       .new_path = "b"},
      {.name = "symlink_replace",
       .fixture = {File("target"), Symlink("a", "target"), File("longer")},
       .old_path = "a",
       .new_path = "longer"},
      // RenameObservedAtomic's swap, including different types and parents.
      // The child and '..' must follow the directory, not its name.
      {.name = "exchange_files",
       .fixture = {File("a"), File("longer")},
       .old_path = "a",
       .new_path = "longer",
       .flags = RENAME_EXCHANGE},
      {.name = "exchange_file_dir",
       .fixture = {Dir("p"), Dir("q"), File("p/a"), Dir("q/b"),
                   File("q/b/child")},
       .old_path = "p/a",
       .new_path = "q/b",
       .flags = RENAME_EXCHANGE,
       .extra_names = {"q/b/..", "p/a/child", "p/a/.."}},
      {.name = "noreplace_free",
       .fixture = {File("a")},
       .old_path = "a",
       .new_path = "b",
       .flags = RENAME_NOREPLACE},
      // F321: RENAME_WHITEOUT leaves a whiteout (a character device 0/0) at
      // the old name; the new name's old object, if any, is replaced.
      {.name = "whiteout_free",
       .fixture = {File("a")},
       .old_path = "a",
       .new_path = "b",
       .flags = RENAME_WHITEOUT},
      {.name = "whiteout_replace",
       .fixture = {File("a"), File("longer")},
       .old_path = "a",
       .new_path = "longer",
       .flags = RENAME_WHITEOUT},
      {.name = "whiteout_dir_across",
       .fixture = {Dir("p"), Dir("q"), Dir("p/d"), File("p/d/child")},
       .old_path = "p/d",
       .new_path = "q/d",
       .flags = RENAME_WHITEOUT,
       .extra_names = {"q/d/..", "q/d/child"}},
      {.name = "whiteout_noreplace_free",
       .fixture = {File("a")},
       .old_path = "a",
       .new_path = "b",
       .flags = RENAME_WHITEOUT | RENAME_NOREPLACE},
      {.name = "EEXIST_whiteout_noreplace",
       .fixture = {File("a"), File("b")},
       .old_path = "a",
       .new_path = "b",
       .flags = RENAME_WHITEOUT | RENAME_NOREPLACE,
       .errnos = {"EEXIST"}},
      {.name = "EINVAL_whiteout_exchange",
       .fixture = {File("a"), File("b")},
       .old_path = "a",
       .new_path = "b",
       .flags = RENAME_WHITEOUT | RENAME_EXCHANGE,
       .errnos = {"EINVAL"}},
      // Hard links: compare the identity and link-count relations directly
      // with the native twin, including the surviving link.
      {.name = "same_inode",
       .fixture = {File("a"), Hardlink("b", "a")},
       .old_path = "a",
       .new_path = "b"},
      {.name = "replace_linked_file",
       .fixture = {File("a"), File("longer"), Hardlink("other", "longer")},
       .old_path = "a",
       .new_path = "longer"},
      {.name = "move_linked_file",
       .fixture = {File("a"), Hardlink("other", "a")},
       .old_path = "a",
       .new_path = "b"},
      // Names are bytes, not UTF-8; the one-over case below keeps ENAMETOOLONG.
      {.name = "name_max",
       .fixture = {File("a")},
       .old_path = "a",
       .new_path = std::string(kNameMax, 'n')},
      {.name = "non_utf8",
       .fixture = {File("a\x80\xff")},
       .old_path = "a\x80\xff",
       .new_path = "b\xfe\x80"},
      // The cache is never wrong: non-default mode and a second link make the
      // moved object's attributes distinguishable. Times use before/after
      // relations, never wall-clock equality between independent trees.
      {.name = "attributes",
       .fixture = {File("a"), Hardlink("other", "a"),
                   Chmod("a", kOwnerWritesGroupReads)},
       .old_path = "a",
       .new_path = "b"},
      {.name = "EACCES",
       .fixture = {Dir("d"), File("d/a"), Chmod("d", kNobodyWrites)},
       .old_path = "d/a",
       .new_path = "d/b",
       .caller = Alice(),
       .errnos = {"EACCES"}},
      {.name = "EPERM",
       .fixture = {Dir("t"), File("t/f"), Chown("t/f", kAliceUid, kAliceGid),
                   Chmod("t", kSticky)},
       .old_path = "t/f",
       .new_path = "t/g",
       .caller = Bob(),
       .errnos = {"EPERM"}},
      {.name = "EEXIST",
       .fixture = {File("a"), File("b")},
       .old_path = "a",
       .new_path = "b",
       .flags = RENAME_NOREPLACE,
       .errnos = {"EEXIST"}},
      {.name = "EINVAL_ancestor",
       .fixture = {Dir("p"), Dir("p/q")},
       .old_path = "p",
       .new_path = "p/q/r",
       .errnos = {"EINVAL"}},
      {.name = "EINVAL_flags",
       .fixture = {File("a"), File("b")},
       .old_path = "a",
       .new_path = "b",
       .flags = RENAME_NOREPLACE | RENAME_EXCHANGE,
       .errnos = {"EINVAL"}},
      {.name = "EISDIR",
       .fixture = {File("f"), Dir("d")},
       .old_path = "f",
       .new_path = "d",
       .errnos = {"EISDIR"}},
      {.name = "ENOTDIR_dir_over_file",
       .fixture = {Dir("d"), File("f")},
       .old_path = "d",
       .new_path = "f",
       .errnos = {"ENOTDIR"}},
      {.name = "ENOTDIR_trailing_slash",
       .fixture = {File("f")},
       .old_path = "f/",
       .new_path = "g",
       .errnos = {"ENOTDIR"}},
      {.name = "ENOTEMPTY",
       .fixture = {Dir("d1"), Dir("d2"), File("d2/x")},
       .old_path = "d1",
       .new_path = "d2",
       // The native xfs answers EEXIST here (measured by this
       // test; the xfs source was not traced to the line).
       .errnos = {"ENOTEMPTY", "EEXIST"}},
      {.name = "ENOENT_source",
       .fixture = {File("b")},
       .old_path = "missing",
       .new_path = "b",
       .errnos = {"ENOENT"}},
      {.name = "ENOENT_exchange_destination",
       .fixture = {File("a")},
       .old_path = "a",
       .new_path = "missing",
       .flags = RENAME_EXCHANGE,
       .errnos = {"ENOENT"}},
      {.name = "ENAMETOOLONG",
       .fixture = {File("a")},
       .old_path = "a",
       .new_path = LongName(),
       .errnos = {"ENAMETOOLONG"}},
      // F330: the backing filesystem full. A new name in a directory with no
      // room for it needs a block; btrfs keeps the space of its trees apart,
      // and has it.
      {.name = "ENOSPC_into_full_directory",
       .fixture = {File("a"), FullDir("d")},
       .old_path = "a",
       .new_path = Path("d", std::string(kNameMax, 'n')),
       .errnos = OnBtrfs() ? std::vector<std::string>{"ok"}
                           : std::vector<std::string>{"ENOSPC"},
       .scarce = Scarce::kSpace},
      {.name = "ENOSPC_directory_into_full_directory",
       .fixture = {Dir("a"), File("a/child"), FullDir("d")},
       .old_path = "a",
       .new_path = Path("d", std::string(kNameMax, 'n')),
       .errnos = OnBtrfs() ? std::vector<std::string>{"ok"}
                           : std::vector<std::string>{"ENOSPC"},
       .extra_names = {"a/.."},
       .scarce = Scarce::kSpace},
      // These need no new block.
      {.name = "full_replace",
       .fixture = {File("a"), File("longer")},
       .old_path = "a",
       .new_path = "longer",
       .errnos = NeedsNoBlock(),
       .scarce = Scarce::kSpace},
      {.name = "full_exchange",
       .fixture = {File("a"), Dir("d"), File("d/b")},
       .old_path = "a",
       .new_path = "d/b",
       .flags = RENAME_EXCHANGE,
       .errnos = NeedsNoBlock(),
       .scarce = Scarce::kSpace},
      // The whiteout is a new object: the twin says whether there is room.
      {.name = "full_whiteout",
       .fixture = {File("a"), File("b")},
       .old_path = "a",
       .new_path = "b",
       .flags = RENAME_WHITEOUT,
       .errnos = {"ok", "ENOSPC"},
       .scarce = Scarce::kSpace},
      {.name = "ELOOP",
       .fixture = {File("a"), Symlink("l1", "l2"), Symlink("l2", "l1")},
       .old_path = "a",
       .new_path = "l1/x",
       .errnos = {"ELOOP"}},
      {.name = "EROFS",
       .fixture = {File("a")},
       .old_path = "a",
       .new_path = "b",
       .read_only = true,
       .errnos = {"EROFS"}},
  };
}

// The name of the `n`-th file of a kFullDir, kNameMax bytes.
std::string FullDirEntry(int n) {
  return absl::StrFormat("%0*d", static_cast<int>(kNameMax), n);
}

// How many files a kFullDir holds: a directory of the twin tree takes names
// until it has blocks and then takes one more. (xfs keeps the first names in
// the inode; btrfs's directories have no blocks, and any number does.)
absl::StatusOr<int> FullDirEntries() {
  constexpr int kMany = 200;  // chosen: more than a block of 4096 holds
  std::string dir = Path(Twin(), "full-dir-trial");
  RETURN_IF_ERROR(Mkdir(dir));
  bool has_blocks = false;
  for (int n = 0; n < kMany; ++n) {
    ASSIGN_OR_RETURN(struct stat before, syscalls::stat(dir));
    RETURN_IF_ERROR(WriteFile(Path(dir, FullDirEntry(n)), ""));
    ASSIGN_OR_RETURN(struct stat after, syscalls::stat(dir));
    if (before.st_blocks > 0 && after.st_blocks > before.st_blocks) return n;
    has_blocks = after.st_blocks > 0;
  }
  if (!has_blocks) return 1;
  return InternalErrorBuilder() << "the directory never grew";
}

absl::Status BuildFullDir(std::string_view path) {
  static const absl::NoDestructor<absl::StatusOr<int>> kEntries(
      FullDirEntries());
  RETURN_IF_ERROR(kEntries->status());
  RETURN_IF_ERROR(Mkdir(path));
  for (int n = 0; n < **kEntries; ++n) {
    RETURN_IF_ERROR(WriteFile(Path(path, FullDirEntry(n)), ""));
  }
  return absl::OkStatus();
}

absl::Status Build(std::string_view root, const std::vector<Item> &fixture) {
  for (const Item &item : fixture) {
    std::string path = Path(root, item.path);
    switch (item.kind) {
      case Item::Kind::kFile:
        // The name in the contents makes every file's size its own.
        RETURN_IF_ERROR(WriteFile(path, absl::StrCat("data of ", item.path)));
        break;
      case Item::Kind::kDir:
        RETURN_IF_ERROR(Mkdir(path));
        break;
      case Item::Kind::kFullDir:
        RETURN_IF_ERROR(BuildFullDir(path));
        break;
      case Item::Kind::kSymlink:
        RETURN_IF_ERROR(syscalls::symlink(item.arg, path));
        break;
      case Item::Kind::kHardlink:
        RETURN_IF_ERROR(BackingLinkat(DirFd::kCwd, Path(root, item.arg),
                                      DirFd::kCwd, path, 0));
        break;
      case Item::Kind::kChmod:
        RETURN_IF_ERROR(syscalls::chmod(path, item.mode));
        break;
      case Item::Kind::kChown:
        RETURN_IF_ERROR(BackingFchownat(DirFd::kCwd, path, item.uid, item.gid,
                                        AT_SYMLINK_NOFOLLOW));
        break;
    }
  }
  return absl::OkStatus();
}

// Every name the case's fixture or call mentions, once, without a trailing
// slash, and "." for the case's directory. A name over NAME_MAX is left out:
// no cache holds an ENAMETOOLONG, so dcfs asks the backing for it each time,
// which reads the directory's inode from the disk once the caches are dropped
// (measured: 56 sectors on ext4). Whether it was created shows in the listing
// of ".".
std::vector<std::string> ObservedNames(const Case &c) {
  std::vector<std::string> names = {"."};
  auto add = [&](std::string_view name) {
    name = absl::StripSuffix(name, "/");
    if (name.size() > kNameMax) return;
    for (const std::string &seen : names) {
      if (seen == name) return;
    }
    names.emplace_back(name);
  };
  for (const Item &item : c.fixture) add(item.path);
  add(c.old_path);
  add(c.new_path);
  for (const std::string &name : c.extra_names) add(name);
  return names;
}

using ObjectKey = std::pair<dev_t, ino_t>;
struct BeforeObject {
  size_t name_index;  // into the observed names
  struct stat st;
};
using Before = absl::btree_map<ObjectKey, BeforeObject>;

absl::StatusOr<Before> Remember(std::string_view root,
                                const std::vector<std::string> &names) {
  Before before;
  for (size_t i = 0; i < names.size(); ++i) {
    auto st =
        BackingFstatat(DirFd::kCwd, Path(root, names[i]), AT_SYMLINK_NOFOLLOW);
    if (st.ok()) {
      before.emplace(ObjectKey(st->st_dev, st->st_ino),
                     BeforeObject{.name_index = i, .st = *st});
      continue;
    }
    // A name that is not there (ENOENT), has a file for a parent (ENOTDIR) or
    // goes through a symlink loop (ELOOP) is a case's fixture, not a failure.
    int error = StatusToErrno(st.status());
    if (error != ENOENT && error != ENOTDIR && error != ELOOP) {
      return st.status();
    }
  }
  return before;
}

// The latest mtime or ctime of the remembered objects.
struct timespec NewestTime(const Before &before) {
  struct timespec newest = {};
  for (const auto &[key, object] : before) {
    for (const struct timespec &time : {object.st.st_mtim, object.st.st_ctim}) {
      if (std::pair(time.tv_sec, time.tv_nsec) >
          std::pair(newest.tv_sec, newest.tv_nsec)) {
        newest = time;
      }
    }
  }
  return newest;
}

int TimeOrder(absl::Time after, absl::Time before) {
  if (after == before) return 0;
  return after < before ? -1 : 1;
}

// A line for each of `names` under `root`: its errno, or its type and mode,
// link count, size, owner, which earlier name names the same object, and for a
// directory its listing. Given the `before` of Remember, a name also says which
// remembered name its object was and the order of its mtime and ctime against
// that object's earlier ones. Names are numbered, not printed: one is 256
// bytes.
absl::StatusOr<std::vector<std::string>> Observe(
    std::string_view root, const std::vector<std::string> &names,
    absl::optional_ref<const Before> before = std::nullopt) {
  absl::btree_map<ObjectKey, size_t> first_name;
  std::vector<std::string> lines;
  for (size_t i = 0; i < names.size(); ++i) {
    std::string path = Path(root, names[i]);
    absl::StatusOr<struct stat> st =
        BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW);
    if (!st.ok()) {
      lines.push_back(absl::StrFormat("#%d %s", i, Outcome(st.status())));
      continue;
    }
    size_t same =
        first_name.emplace(std::pair(st->st_dev, st->st_ino), i).first->second;
    std::string line = absl::StrFormat(
        "#%d mode=%07o links=%d size=%d owner=%d:%d object=#%d", i, st->st_mode,
        st->st_nlink, st->st_size, st->st_uid, st->st_gid, same);
    if (before.has_value()) {
      auto original = before->find(ObjectKey(st->st_dev, st->st_ino));
      if (original == before->end()) {
        absl::StrAppend(&line, " original=foreign");
      } else {
        const struct stat &old = original->second.st;
        absl::StrAppend(&line, " original=#", original->second.name_index,
                        " mtime_order=",
                        TimeOrder(absl::TimeFromTimespec(st->st_mtim),
                                  absl::TimeFromTimespec(old.st_mtim)),
                        " ctime_order=",
                        TimeOrder(absl::TimeFromTimespec(st->st_ctim),
                                  absl::TimeFromTimespec(old.st_ctim)));
      }
    }
    if (S_ISDIR(st->st_mode)) {
      ASSIGN_OR_RETURN(std::vector<std::string> entries, ListDirectory(path));
      absl::StrAppend(&line, " entries=[", absl::StrJoin(entries, ","), "]");
    }
    lines.push_back(std::move(line));
  }
  return lines;
}

// The renameat2 of `c` in the tree at `root`, as its caller, in a child: the
// errno's name.
absl::StatusOr<std::string> Rename(std::string_view root, const Case &c) {
  return InChild(
      [&]() -> absl::StatusOr<std::string> {
        return Outcome(BackingRenameat2(DirFd::kCwd, Path(root, c.old_path),
                                        DirFd::kCwd, Path(root, c.new_path),
                                        c.flags));
      },
      c.caller);
}

// Binds `root` onto `mountpoint` read-only.
absl::Status BindReadOnly(std::string_view root, std::string_view mountpoint) {
  RETURN_IF_ERROR(BackingMount(std::string(root).c_str(), mountpoint, nullptr,
                               MS_BIND, nullptr));
  absl::Status remounted = BackingMount(
      nullptr, mountpoint, nullptr, MS_BIND | MS_REMOUNT | MS_RDONLY, nullptr);
  if (!remounted.ok()) {
    absl::Status unmounted = BackingUmount2(mountpoint, 0);
    if (!unmounted.ok()) remounted = std::move(unmounted);
  }
  return remounted;
}

// The case's call on the tree at `root`, through a read-only bind of it if the
// case asks, with the mount gone again afterwards.
absl::StatusOr<std::string> Call(const Case &c, std::string_view root,
                                 std::string_view side) {
  if (!c.read_only) return Rename(root, c);
  std::string mountpoint = ReadOnlyMount(side);
  RETURN_IF_ERROR(BindReadOnly(root, mountpoint));
  absl::Cleanup unbind = [&] {
    EXPECT_THAT(BackingUmount2(mountpoint, 0), IsOk());
  };
  return Rename(mountpoint, c);
}

absl::Status SyncBacking() {
  ASSIGN_OR_RETURN(FileDescriptor dir,
                   syscalls::open(Twin(), O_RDONLY | O_DIRECTORY));
  return BackingSyncfs(dir);
}

// Takes every free block of the filesystem that holds `path`, a new file; as
// root, so ext4's reserve too.
absl::Status TakeAllSpace(const std::string &path) {
  constexpr off_t kFirst = off_t{64} << 20;
  ASSIGN_OR_RETURN(FileDescriptor filler,
                   syscalls::open(path, O_CREAT | O_EXCL | O_RDWR, 0600));
  off_t size = 0;
  for (off_t chunk = kFirst; chunk > 0;) {
    absl::Status took = BackingFallocate(filler, 0, size, chunk);
    if (took.ok()) {
      size += chunk;
    } else if (StatusToErrno(took) == ENOSPC) {
      chunk /= 2;
    } else {
      return took;
    }
  }
  return absl::OkStatus();
}

// Alice's hard limit of blocks: `kilobytes`, or none if 0. guest/init mounted
// the disk without quota options, so the limits are turned on here
// (fs/quota/dquot.c:dquot_quota_enable).
absl::Status LimitAlice(uint64_t kilobytes) {
  struct if_dqblk limit = {};
  limit.dqb_bhardlimit = kilobytes;
  limit.dqb_valid = QIF_BLIMITS;
  return syscalls::quotactl(QCMD(Q_SETQUOTA, USRQUOTA), "/dev/vdb",
                            static_cast<int>(kAliceUid), &limit);
}

std::string Filler() { return absl::StrCat(TestTmp(), "/filler"); }

absl::Status MakeScarce(Scarce what) {
  switch (what) {
    case Scarce::kNothing:
      return absl::OkStatus();
    case Scarce::kSpace:
      RETURN_IF_ERROR(SyncBacking());
      return TakeAllSpace(Filler());
    case Scarce::kQuota:
      return LimitAlice(1);
  }
  return InternalErrorBuilder() << "no such Scarce";
}

absl::Status MakePlenty(Scarce what) {
  switch (what) {
    case Scarce::kNothing:
      return absl::OkStatus();
    case Scarce::kSpace:
      RETURN_IF_ERROR(syscalls::unlink(Filler()));
      // Some give the blocks back only when the removal is on the disk.
      return SyncBacking();
    case Scarce::kQuota:
      return LimitAlice(0);
  }
  return InternalErrorBuilder() << "no such Scarce";
}

pid_t &DaemonPid() {
  static pid_t pid = 0;
  return pid;
}

// The daemon of the environment: its counters file (a path no other test of
// this guest uses), its mount and its pid.
DaemonCounters Daemon() {
  return {.counters = "/tmp/rename-diff-counters",
          .mount = std::string(kMnt),
          .pid = DaemonPid()};
}

void CheckCase(const Case &c) {
  std::vector<std::string> names = ObservedNames(c);
  std::string native = Path(Twin(), c.name);
  std::string served = Path(kMnt, c.name);
  ASSERT_THAT(Mkdir(native), IsOk());
  ASSERT_THAT(Mkdir(served), IsOk());
  ASSERT_THAT(Build(native, c.fixture), IsOk());
  ASSERT_THAT(Build(served, c.fixture), IsOk());
  // Remembered first: the last thing done before the call is the listing.
  ASSERT_OK_AND_ASSIGN(Before native_objects, Remember(native, names));
  ASSERT_OK_AND_ASSIGN(Before served_objects, Remember(served, names));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> native_before,
                       Observe(native, names));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> served_before,
                       Observe(served, names));
  ASSERT_EQ(served_before, native_before) << "the fixtures differ";

  ASSERT_THAT(MakeScarce(c.scarce), IsOk());
  // Each call after a tick past the times it is compared with: the
  // orders below are whether the call moved a time, and until Linux 6.13
  // a time moves with the tick (coarse_clock.h), which the native call,
  // fast, and the one through dcfs, slower, otherwise often fall on either
  // side of.
  ASSERT_THAT(WaitOutACoarseStamp(NewestTime(native_objects)), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string native_outcome, Call(c, native, "native"));
  ASSERT_THAT(WaitOutACoarseStamp(NewestTime(served_objects)), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string served_outcome, Call(c, served, "dcfs"));
  ASSERT_THAT(MakePlenty(c.scarce), IsOk());
  EXPECT_THAT(c.errnos, ::testing::Contains(native_outcome)) << "the backing";
  if (c.scarce == Scarce::kSpace && c.errnos.size() > 1 &&
      served_outcome != native_outcome) {
    // Whether this rename finds room depends on the last blocks and inodes,
    // which the native call may have taken or freed. The backing filesystem
    // answered dcfs's call too: its own view of that tree is the oracle then.
    EXPECT_THAT(c.errnos, ::testing::Contains(served_outcome)) << "dcfs";
    ASSERT_OK_AND_ASSIGN(std::vector<std::string> backing_after,
                         Observe(Path(Src(), c.name), names));
    EXPECT_EQ(backing_after != served_before, served_outcome == "ok");
    EXPECT_THAT(Observe(served, names), IsOkAndHolds(backing_after));
    return;
  }
  EXPECT_EQ(served_outcome, native_outcome) << "dcfs";

  ASSERT_OK_AND_ASSIGN(std::vector<std::string> native_after,
                       Observe(native, names));
  // A failed call changes nothing; success is compared only with the twin.
  if (native_outcome != "ok") {
    EXPECT_EQ(native_after, native_before) << "the backing changed";
  }
  ASSERT_OK_AND_ASSIGN(native_after, Observe(native, names, native_objects));

  // The case's directory is stat'ed outside the window. Phase 1 leaves the
  // directory's own attributes unknown and a failed call does not restore them
  // (ReresolveAfterFailure re-reads the names only), so on xfs and btrfs the
  // first stat of it reads the disk (measured: 73 and 64 sectors in the
  // ENOTEMPTY case; ext4 keeps the inode block in memory). That is a cost
  // dcfs documents ("safe, not free"), not a wrong answer: it is reported, not
  // pinned here.
  ASSERT_THAT(syscalls::stat(served).status(), IsOk());
  if ((c.flags & RENAME_WHITEOUT) != 0 && native_outcome == "ok") {
    // A whiteout that succeeded left the old name unknown (the model's
    // WhiteoutEntry): dcfs reads that one name from the backing filesystem.
    // Ask for it before the caches are dropped, so the stat does not warm the
    // directory's block for the names the check below covers.
    ASSERT_THAT(syscalls::stat(Path(served, c.old_path)).status(), IsOk());
  }

  // What dcfs holds now is what the backing holds. With the kernel's caches
  // gone, what dcfs answers for the served tree is its own cache's: a name it
  // left unknown after the failure would be read from the disk now, which the
  // counter shows. Dropping caches after stat(served) ensures backing
  // filesystem metadata pages warmed by the stat are evicted (critical on
  // btrfs where directory items and inodes share metadata leaves), while dcfs
  // retains served's attributes in its daemon cache.
  ASSERT_THAT(DropCachesQuiesced(Src()), IsOk());
  // The kernel's FORGETs of what the drop evicted are in flight: the last of
  // a removed object (the file a rename replaced) makes the daemon close the
  // descriptor it kept for it, and the backing filesystem then frees the
  // object, reading the device (RenameDiffForgetTest). The window starts
  // when the daemon has handled them all.
  ASSERT_THAT(WaitForForgets(Daemon()), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t reads_before, CostCgroupReadRequests(kDevice));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> served_after,
                       Observe(served, names, served_objects));
  ASSERT_OK_AND_ASSIGN(uint64_t reads_after, CostCgroupReadRequests(kDevice));
  EXPECT_EQ(served_after, native_after) << "dcfs after the call";
  EXPECT_EQ(reads_after, reads_before)
      << "dcfs read the backing device to answer after rename";
}

TEST(RenameDiffTest, DcfsAnswersAsTheBackingDoes) {
  for (const Case &c : Cases()) {
    SCOPED_TRACE(c.name);
    ASSERT_NO_FATAL_FAILURE(CheckCase(c));
  }
}

// F330: alice over her quota moves a file into a directory of hers that needs
// a block for its name. ext4 alone: the answer is the kernel's quota code's,
// whatever the filesystem, and xfs and btrfs need another setup for it.
TEST(RenameDiffQuotaTest, DcfsAnswersAsTheBackingDoes) {
  if (!BackingIs(EXT4_SUPER_MAGIC)) return;
  ASSERT_THAT(
      syscalls::quotactl(QCMD(Q_QUOTAON, USRQUOTA), "/dev/vdb", 0, nullptr),
      IsOk());
  std::vector<Item> fixture = {FullDir("d"), File("a"),
                               Chown("d", kAliceUid, kAliceGid),
                               Chown(".", kAliceUid, kAliceGid)};
  std::string into = Path("d", std::string(kNameMax, 'n'));
  CheckCase({.name = "EDQUOT",
             .fixture = fixture,
             .old_path = "a",
             .new_path = into,
             .caller = Alice(),
             .errnos = {"EDQUOT"},
             .scarce = Scarce::kQuota});
  // Root is not held to a quota.
  CheckCase({.name = "root_past_the_quota",
             .fixture = fixture,
             .old_path = "a",
             .new_path = into,
             .scarce = Scarce::kQuota});
}

// The renames that ARenameThatCannotBeRecordedIsNotMade asks for in its
// directory while the cache can record none.
std::vector<Case> UnrecordedRenames() {
  return {
      {.name = "replace", .old_path = "a", .new_path = "longer"},
      {.name = "noreplace",
       .old_path = "a",
       .new_path = "free",
       .flags = RENAME_NOREPLACE},
      {.name = "exchange",
       .old_path = "a",
       .new_path = "d/b",
       .flags = RENAME_EXCHANGE},
      {.name = "whiteout",
       .old_path = "a",
       .new_path = "free",
       .flags = RENAME_WHITEOUT},
      {.name = "directory", .old_path = "d", .new_path = "free"},
  };
}

// F330: the cache database's disk full. A rename is recorded before it is made
// (phase 1), so one that cannot be is refused with ENOSPC and not made; one
// that is made replies so. The database's log has room for some changes when
// the disk fills, so a file goes back and forth until a rename is refused.
TEST(RenameDiffFullCacheTest, ARenameThatCannotBeRecordedIsNotMade) {
  // A daemon of its own: the log of one that has made many changes has room
  // for any number of them, as SQLite writes it from its start again.
  constexpr int kMany = 1000;  // chosen: more than a new log has room for
  std::string native = Path(TestTmp(), "full_src");
  std::string served = Path(TestTmp(), "full_mnt");
  std::string cache = Path(TestTmp(), "full_cache");
  std::string filler = Path(cache, "filler");
  for (const std::string &dir : {native, served, cache}) {
    ASSERT_THAT(Mkdir(dir), IsOk());
  }
  ASSERT_THAT(BackingMount("cache", cache, "tmpfs", 0, "size=16m"), IsOk());
  absl::Cleanup unmount_cache = [&] {
    EXPECT_THAT(BackingUmount2(cache, 0), IsOk());
  };
  ASSERT_OK_AND_ASSIGN(std::unique_ptr<DaemonMount> mount,
                       StartDcfsMount({.source = native,
                                       .mountpoint = served,
                                       .cache_db = Path(cache, "dcfs.db")}));
  absl::Cleanup unmount = [&] { EXPECT_THAT(mount->Unmount(), IsOk()); };
  std::vector<std::string> names = {
      ".", "a", "longer", "d", "d/b", "free", "to", "fro",
  };
  ASSERT_THAT(Build(served, {File("a"), File("longer"), Dir("d"), File("d/b"),
                             File("to")}),
              IsOk());
  ASSERT_THAT(Observe(served, names), IsOk());
  ASSERT_THAT(TakeAllSpace(filler), IsOk());

  Case back_and_forth = {.old_path = "to", .new_path = "fro"};
  std::string outcome = "ok";
  for (int n = 0; n < kMany && outcome == "ok"; ++n) {
    ASSERT_OK_AND_ASSIGN(outcome, Rename(served, back_and_forth));
    bool made =
        syscalls::stat(Path(native, back_and_forth.new_path)).status().ok();
    ASSERT_EQ(made, outcome == "ok")
        << "rename " << n << " replied " << outcome;
    std::swap(back_and_forth.old_path, back_and_forth.new_path);
  }
  EXPECT_EQ(outcome, "ENOSPC");

  ASSERT_OK_AND_ASSIGN(std::vector<std::string> before, Observe(native, names));
  for (const Case &c : UnrecordedRenames()) {
    SCOPED_TRACE(c.name);
    EXPECT_THAT(Rename(served, c), IsOkAndHolds(std::string("ENOSPC")));
    EXPECT_THAT(Observe(native, names), IsOkAndHolds(before))
        << "the backing filesystem changed";
  }
  ASSERT_THAT(syscalls::unlink(filler), IsOk());
  ASSERT_THAT(DropCachesQuiesced(native), IsOk());
  EXPECT_THAT(Observe(served, names), IsOkAndHolds(before));
  // Refused, they left nothing behind that stops the next.
  EXPECT_THAT(Rename(served, UnrecordedRenames().front()),
              IsOkAndHolds(std::string("ok")));
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> after, Observe(native, names));
  EXPECT_NE(after, before);
  EXPECT_THAT(Observe(served, names), IsOkAndHolds(after));
}

// The counter the zero-reads check above relies on reads 0 for a device its
// cgroup never touched, so it passes whatever dcfs does if it cannot see a
// read at all (a wrong device, a missing io.stat line). With the caches
// dropped, the test's own stat of a file of the twin tree must read the disk
// and move it.
TEST(RenameDiffCounterTest, SeesAReadOfTheBackingDevice) {
  std::string probe = Path(Twin(), "counter-probe");
  ASSERT_THAT(WriteFile(probe, "x"), IsOk());
  ASSERT_THAT(DropCachesQuiesced(Src()), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t reads_before, CostCgroupReadRequests(kDevice));
  ASSERT_THAT(syscalls::stat(probe).status(), IsOk());
  ASSERT_OK_AND_ASSIGN(uint64_t reads_after, CostCgroupReadRequests(kDevice));
  EXPECT_GT(reads_after, reads_before)
      << "the cost cgroup's counter did not see a read of the disk";
}

// The reads of the backing device that the cost cgroup is charged between the
// close of the file `name` of the served tree and the daemon's last FORGET
// that follows the drop of the caches (WaitForForgets). The file is open across
// the rename that replaces it, so that the kernel cannot send its FORGET before
// the close. Other FORGETs (of the renamed file) may fall before the first
// sample or after it, which can only add reads.
absl::StatusOr<uint64_t> ReadsAtTheLastForget(std::string_view name) {
  std::string dir = Path(kMnt, name);
  RETURN_IF_ERROR(Mkdir(dir));
  RETURN_IF_ERROR(WriteFile(Path(dir, "a"), "a"));
  RETURN_IF_ERROR(WriteFile(Path(dir, "longer"), "longer"));
  ASSIGN_OR_RETURN(FileDescriptor held,
                   syscalls::open(Path(dir, "longer"), O_RDONLY));
  RETURN_IF_ERROR(BackingRenameat2(DirFd::kCwd, Path(dir, "a"), DirFd::kCwd,
                                   Path(dir, "longer"), 0));
  RETURN_IF_ERROR(DropCachesQuiesced(Src()));
  ASSIGN_OR_RETURN(uint64_t before, CostCgroupReadRequests(kDevice));
  RETURN_IF_ERROR(held.Close());
  RETURN_IF_ERROR(DropCaches(Src()));
  RETURN_IF_ERROR(WaitForForgets(Daemon()));
  ASSIGN_OR_RETURN(uint64_t after, CostCgroupReadRequests(kDevice));
  return after - before;
}

// Why CheckCase waits for the daemon's FORGETs before it samples the device:
// the last FORGET of a replaced file makes the daemon close the descriptor it
// kept for it (DirCacheFS::Forget), the backing filesystem frees the file
// then, and on ext4 that reads its bitmaps, group descriptor and inode table
// (measured: 17 requests with the caches dropped; the count is not pinned, as
// it depends on which bitmap and table blocks the filesystem has cached). xfs
// frees in a worker outside the cost cgroup (measured 0) and btrfs reads one
// request, so only ext4 is pinned.
TEST(RenameDiffForgetTest, ReplacedFileIsFreedAtItsLastForget) {
  ASSERT_OK_AND_ASSIGN(uint64_t replaced, ReadsAtTheLastForget("held"));
  ASSERT_OK_AND_ASSIGN(struct statfs backing, syscalls::statfs(Src()));
  if (backing.f_type == EXT4_SUPER_MAGIC) {
    EXPECT_GE(replaced, 1u) << "ext4 freed a replaced file without a read";
  }
}

class RenameDiffEnvironment : public ::testing::Environment {
 public:
  void SetUp() override { ASSERT_THAT(Prepare(), IsOk()); }

  void TearDown() override {
    // SetUp may have failed before it mounted.
    if (mount_ != nullptr) EXPECT_THAT(mount_->Unmount(), IsOk());
  }

 private:
  absl::Status Prepare() {
    RETURN_IF_ERROR(Mkdir(Src()));
    RETURN_IF_ERROR(Mkdir(Twin()));
    RETURN_IF_ERROR(Mkdir(ReadOnlyMount("native")));
    RETURN_IF_ERROR(Mkdir(ReadOnlyMount("dcfs")));
    RETURN_IF_ERROR(CountInto(Daemon().counters));

    ASSIGN_OR_RETURN(mount_, StartDcfsMount({.source = Src(),
                                             .mountpoint = std::string(kMnt),
                                             .cache_db = "/cache/dcfs.db"}));
    ASSIGN_OR_RETURN(pid_t pid, mount_->Running());
    DaemonPid() = pid;
    return absl::OkStatus();
  }

  std::unique_ptr<DaemonMount> mount_;
};

::testing::Environment *const kEnvironment =
    ::testing::AddGlobalTestEnvironment(new RenameDiffEnvironment);

}  // namespace
}  // namespace dcfs
