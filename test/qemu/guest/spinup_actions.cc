// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/spinup_actions.h"

#include <bits/time.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/process.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

// A day and an hour: past the quiet kernel's expiry of a day
// (vm.dirty_expire_centisecs) and the 12 hours of lazytime and of dirtytime.
constexpr int64_t kSecondsPerHour = 3600;
constexpr int64_t kIdleStepSeconds = 25 * kSecondsPerHour;
// The populated tree: directories, files in each.
constexpr int kDirs = 4;
constexpr int kFilesPerDir = 10;
constexpr int kSubFiles = 3;
// A burst treats its files in groups of four: one is chmodded, one renamed,
// one unlinked, one given an xattr.
constexpr size_t kGroup = 4;
constexpr size_t kChmodAt = 0;
constexpr size_t kRenameAt = 1;
constexpr size_t kUnlinkAt = 2;
constexpr size_t kXattrAt = 3;
constexpr mode_t kPrivateMode = 0600;
// The most bytes of xattr names a walk asks for.
constexpr size_t kListBytes = 512;
constexpr std::string_view kDropCaches = "/proc/sys/vm/drop_caches";
constexpr std::string_view kShrinkerDir = "/sys/kernel/debug/shrinker";

// Mounts debugfs if the shrinker directory is not there, and lists it.
absl::StatusOr<std::vector<std::string>> ListShrinkers() {
  if (!ListDirectory(kShrinkerDir).ok()) {
    RETURN_IF_ERROR(
        BackingMount("debugfs", "/sys/kernel/debug", "debugfs", 0, nullptr));
  }
  return ListDirectory(kShrinkerDir);
}

// Scans the shrinker in `dir`, once for each memcg and node that counts any,
// and appends what each counted.
absl::Status ScanShrinker(const std::string &dir,
                          std::vector<uint64_t> &counted) {
  ASSIGN_OR_RETURN(std::string counts,
                   ReadFileToString(absl::StrCat(dir, "/count")));
  for (std::string_view line :
       absl::StrSplit(counts, '\n', absl::SkipEmpty())) {
    std::vector<std::string_view> fields =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    for (size_t node = 1; node < fields.size(); ++node) {
      uint64_t nr = 0;
      if (!absl::SimpleAtoi(fields[node], &nr)) {
        return InternalErrorBuilder() << "unreadable count: " << line;
      }
      counted.push_back(nr);
      if (nr == 0) continue;
      RETURN_IF_ERROR(
          WriteStringToFile(absl::StrCat(dir, "/scan"),
                            absl::StrCat(fields[0], " ", node - 1, " ", nr)));
    }
  }
  return absl::OkStatus();
}

}  // namespace

// A user's `ls -lR`: readdir, lstat and listxattr of every entry, readlink of
// a symlink. No file's data is read. Breadth first, each directory's names in
// sorted order (ListDirectory sorts them).
absl::Status Walk(std::string_view root) {
  std::vector<std::string> pending = {std::string(root)};
  for (size_t at = 0; at < pending.size(); ++at) {
    std::string dir = pending[at];
    ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(dir));
    for (const std::string &name : names) {
      std::string path = absl::StrCat(dir, "/", name);
      ASSIGN_OR_RETURN(struct stat st,
                       BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
      std::array<char, kListBytes> list{};
      if (S_ISLNK(st.st_mode)) {
        RETURN_IF_ERROR(
            BackingReadlinkat(DirFd::kCwd, path, list.data(), list.size())
                .status());
        continue;
      }
      RETURN_IF_ERROR(
          BackingListxattr(path, list.data(), list.size()).status());
      if (S_ISDIR(st.st_mode)) pending.push_back(std::move(path));
    }
  }
  return absl::OkStatus();
}

// The user's writes through the mount: create and fill files, chmod some,
// rename some, unlink some, set an xattr on some.
absl::Status Burst(std::string_view mnt, std::string_view prefix, int files) {
  std::string dir = absl::StrCat(mnt, "/d0");
  std::string content(kFileBytes, 'b');
  std::vector<std::string> made;
  for (int index = 0; index < files; ++index) {
    made.push_back(absl::StrCat(dir, "/", prefix, index));
    RETURN_IF_ERROR(WriteFile(made.back(), content));
  }
  constexpr std::string_view kXattr = "user.ratchet";
  constexpr std::array<uint8_t, 1> kValue = {'1'};
  for (size_t at = 0; at + kGroup <= made.size(); at += kGroup) {
    RETURN_IF_ERROR(
        BackingFchmodat(DirFd::kCwd, made[at + kChmodAt], kPrivateMode, 0));
    std::string renamed = absl::StrCat(made[at + kRenameAt], "r");
    RETURN_IF_ERROR(BackingRenameat2(DirFd::kCwd, made[at + kRenameAt],
                                     DirFd::kCwd, renamed, 0));
    RETURN_IF_ERROR(BackingUnlinkat(DirFd::kCwd, made[at + kUnlinkAt], 0));
    RETURN_IF_ERROR(BackingSetxattr(made[at + kXattrAt], kXattr, kValue, 0));
  }
  return absl::OkStatus();
}

// The backing tree dcfs is started over: directories of files, a subdirectory,
// a symlink and an xattr each.
absl::Status Populate(std::string_view backing) {
  std::string content(kFileBytes, 'p');
  constexpr std::array<uint8_t, 1> kValue = {'p'};
  for (int dir = 0; dir < kDirs; ++dir) {
    std::string path = absl::StrCat(backing, "/d", dir);
    RETURN_IF_ERROR(Mkdir(path));
    for (int file = 0; file < kFilesPerDir; ++file) {
      RETURN_IF_ERROR(WriteFile(absl::StrCat(path, "/f", file), content));
    }
    RETURN_IF_ERROR(BackingSetxattr(absl::StrCat(path, "/f1"), "user.populated",
                                    kValue, 0));
    RETURN_IF_ERROR(Mkdir(absl::StrCat(path, "/sub")));
    for (int file = 0; file < kSubFiles; ++file) {
      RETURN_IF_ERROR(WriteFile(absl::StrCat(path, "/sub/s", file), content));
    }
    RETURN_IF_ERROR(
        BackingSymlinkat("f0", DirFd::kCwd, absl::StrCat(path, "/link")));
  }
  return absl::OkStatus();
}

// A day and an hour on, by the real-time clock: set, never waited for.
absl::Status StepClock() {
  ASSIGN_OR_RETURN(struct timespec now,
                   syscalls::clock_gettime(CLOCK_REALTIME));
  return RunCommand(
      {"/bin/date", "-s", absl::StrCat("@", now.tv_sec + kIdleStepSeconds)});
}

// A line that says how far the guest's clocks have gone: what shows that no
// real time passes in a guest with time travel while it idles.
absl::Status SayClocks(std::string_view when) {
  ASSIGN_OR_RETURN(struct timespec mono,
                   syscalls::clock_gettime(CLOCK_MONOTONIC));
  ASSIGN_OR_RETURN(struct timespec boot,
                   syscalls::clock_gettime(CLOCK_BOOTTIME));
  ASSIGN_OR_RETURN(struct timespec real,
                   syscalls::clock_gettime(CLOCK_REALTIME));
  absl::PrintF(
      "SPINUP-CLOCK %s monotonic %lld.%09ld boottime %lld.%09ld "
      "realtime %lld\n",
      when, mono.tv_sec, mono.tv_nsec, boot.tv_sec, boot.tv_nsec, real.tv_sec);
  return absl::OkStatus();
}

// Drops the kernel's caches: the page cache and buffers (drop_caches 1), and
// with `whole` the inodes and dentries too (3).
absl::Status DropCaches(bool whole) {
  return WriteStringToFile(kDropCaches, whole ? "3" : "1");
}

// A line of `count` is the memcg's inode and then one count for each node;
// the write to `scan` is "inode node number" (mm/shrinker_debug.c:
// shrinker_debugfs_scan_write), and calls scan_objects once, no count_objects.
// The number written is the shrinker's own count, which visits every object
// of a super_block at least once (fs/super.c:super_cache_scan: the share of
// each of dentries, inodes and the fs's own is of the count, each scanned
// plus one), at the vfs_cache_pressure of 100 the quiet guest has.
absl::StatusOr<std::vector<uint64_t>> ScanShrinkersOnce(
    std::string_view except_prefix) {
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListShrinkers());
  std::vector<uint64_t> counted;
  for (const std::string &name : names) {
    if (absl::StartsWith(name, except_prefix)) continue;
    RETURN_IF_ERROR(
        ScanShrinker(absl::StrCat(kShrinkerDir, "/", name), counted));
  }
  return counted;
}

absl::StatusOr<std::string> ReadShrinkerCount(std::string_view name_prefix) {
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListShrinkers());
  std::vector<std::string> found;
  for (const std::string &name : names) {
    if (absl::StartsWith(name, name_prefix)) found.push_back(name);
  }
  if (found.size() != 1) {
    return InternalErrorBuilder() << found.size() << " shrinkers named "
                                  << name_prefix << "*, not one";
  }
  return ReadFileToString(absl::StrCat(kShrinkerDir, "/", found[0], "/count"));
}

absl::Status DropAllBut(std::string_view except_prefix,
                        std::string_view only_one) {
  RETURN_IF_ERROR(DropCaches(false));
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListShrinkers());
  size_t found = 0;
  for (const std::string &name : names) {
    if (absl::StartsWith(name, only_one)) ++found;
  }
  if (found != 1) {
    return InternalErrorBuilder()
           << found << " shrinkers named " << only_one << "*, not one: the "
           << "drop must leave out " << except_prefix << "* by a name it knows";
  }
  std::vector<uint64_t> last;
  for (int pass = 0;; ++pass) {
    if (pass == kMaxDropPasses) {
      return InternalErrorBuilder()
             << "the caches do not settle after " << pass
             << " passes; the last counts: " << absl::StrJoin(last, " ");
    }
    ASSIGN_OR_RETURN(std::vector<uint64_t> counted,
                     ScanShrinkersOnce(except_prefix));
    if (pass > 0 && counted == last) break;
    last = std::move(counted);
  }
  return absl::OkStatus();
}

}  // namespace dcfs
