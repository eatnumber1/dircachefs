// SPDX-License-Identifier: MIT
// The design is docs/plan/notes/lane-rootfs-wiring-2026-10-28.md, sections 1
// and 7 (read from the branch step-F207-wire). The tar is read by tar_tree.h;
// the placing below follows TarTree::Resolve, so a symlink of the tar is
// followed inside the extraction root and an absolute target starts at it.
#include "third_party/debian/lane_rootfs_extract.h"

#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdio>  // glibc'"'"'s <stdio.h> defines RENAME_NOREPLACE (as with _GNU_SOURCE).
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_flock.h"
#include "third_party/debian/lane_rootfs_events.h"
#include "third_party/debian/sha256.h"
#include "third_party/debian/tar_tree.h"

namespace dcfs::lane_rootfs {
namespace {

using tar_tree::Outcome;
using tar_tree::Resolved;
using tar_tree::TarEntry;
using tar_tree::TarTree;

constexpr size_t kHashDigits = 64;
// The mode of a directory while it is filled, and of one the tar names no
// entry for.
constexpr mode_t kWorkDirMode = 0700;
// The mode a file is created with, before its own mode is set.
constexpr mode_t kWorkFileMode = 0600;
constexpr mode_t kImplicitDirMode = 0755;
// The permission bits kept: read and execute for everyone. The write bits go
// (the tree is read-only), and so do set-id and sticky: the user owns every
// file, so a set-id bit would only make the files the user's own set-id.
constexpr mode_t kKeptBits = 0555;
// A user must be able to read what it owns.
constexpr mode_t kOwnerFile = 0400;
constexpr mode_t kOwnerDir = 0500;
// The sizes of the read buffer and of the getdents64 buffer are performance
// choices only: both loops read to the end, so any size gives the same result.
constexpr size_t kReadChunk = 1 << 20;
constexpr size_t kDirentBytes = 32768;

mode_t FinalMode(unsigned tar_mode, bool directory) {
  return static_cast<mode_t>((tar_mode & kKeptBits) |
                             (directory ? kOwnerDir : kOwnerFile));
}

int ErrnoOf(const absl::Status &status) {
  return GetErrnoFromStatus(status).value_or(0);
}

absl::StatusOr<std::string> ReadFile(const std::string &path) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  std::string contents;
  std::string chunk(kReadChunk, '\0');
  while (true) {
    ASSIGN_OR_RETURN(size_t n, syscalls::read(fd, chunk.data(), chunk.size()));
    if (n == 0) return contents;
    contents.append(chunk, 0, n);
  }
}

// The key of a `.sha256` file: its first word, 64 lower-case hex digits (the
// rest of a sha256sum line is the file's name). Anything else is refused, so
// the key cannot hold a path separator.
absl::StatusOr<std::string> ReadKey(const std::string &path) {
  ASSIGN_OR_RETURN(std::string text, ReadFile(path));
  const std::string_view trimmed = absl::StripAsciiWhitespace(text);
  const std::string_view word =
      trimmed.substr(0, trimmed.find_first_of(" \t\r\n"));
  if (word.size() != kHashDigits ||
      word.find_first_not_of("0123456789abcdef") != word.npos) {
    return InvalidArgumentErrorBuilder()
           << path << " does not start with a sha256 of 64 lower-case hex "
           << "digits";
  }
  return std::string(word);
}

// mkdir -p, by path (the cache root is a path the caller names).
absl::Status MakeDirectories(const std::string &path) {
  std::string prefix = path.starts_with('/') ? "/" : "";
  for (std::string_view part : absl::StrSplit(path, '/', absl::SkipEmpty())) {
    absl::StrAppend(&prefix, part);
    const absl::Status made = syscalls::mkdir(prefix, 0755);
    if (!made.ok() && ErrnoOf(made) != EEXIST) return made;
    absl::StrAppend(&prefix, "/");
  }
  return absl::OkStatus();
}

absl::Status RemoveContents(const FileDescriptor &dir);

// Removes the entry `entry` of the open directory `dir`, a directory with
// everything below it.
absl::Status RemoveEntry(const FileDescriptor &dir,
                         const DirectoryEntry &entry) {
  if (!entry.directory) return syscalls::unlinkat(dir, entry.name, 0);
  // The d_type said directory a moment ago; openat(2) ERRORS: ENOTDIR,
  // ELOOP, ENOENT need another process to have swapped the name since;
  // EMFILE, ENFILE and ENOMEM are resource limits. All are returned as
  // they are.
  ASSIGN_OR_RETURN(
      FileDescriptor child,
      syscalls::openat(dir, entry.name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW));
  RETURN_IF_ERROR(RemoveContents(child));
  return syscalls::unlinkat(dir, entry.name, AT_REMOVEDIR);
}

// Removes what is below `dir`, an open directory, without following a symlink
// and making a directory writable first (the tree is read-only).
absl::Status RemoveContents(const FileDescriptor &dir) {
  RETURN_IF_ERROR(syscalls::fchmod(dir, kWorkDirMode));
  ASSIGN_OR_RETURN(std::vector<DirectoryEntry> names, ListDirectory(dir));
  for (const DirectoryEntry &entry : names) {
    RETURN_IF_ERROR(RemoveEntry(dir, entry));
  }
  return absl::OkStatus();
}

// The names in the cache root besides the trees
// (formal/README-lane-rootfs-sweep-lock.md, "Protocol and action map").
constexpr std::string_view kLockSuffix = ".lock";
constexpr std::string_view kSweepLock = ".sweep.lock";
constexpr std::string_view kTrashPrefix = "trash.";
constexpr std::string_view kTmpInfix = ".tmp.";
// A choice: the lock files hold nothing, and the trees beside them are
// readable by everyone (kKeptBits).
constexpr mode_t kLockMode = 0644;
// How far a tree that is not published got, on its root's mode, for whoever
// removes it after a crash (the model's bodies, lane_rootfs_mkdtemp.tla:
// empty, partial, then whole or frozen). The sticky bit marks the first two;
// a whole tree's root is kWorkDirMode and a frozen one's has FinalMode,
// which never has it (kKeptBits).
constexpr mode_t kEmptyMark = S_ISVTX | 0700;
constexpr mode_t kPartialMark = S_ISVTX | 0710;
// The note's short key (docs/plan/notes/lane-rootfs-trace-2026-10-30.md,
// "Events"): the first 8 hex digits and the version.
constexpr size_t kShortDigits = 8;
constexpr long long kNanosPerSecond = 1000000000;

// A key, `<64 hex digits>-v<N>`.
bool IsKey(std::string_view name) {
  if (name.size() <= kHashDigits + 2 ||
      name.substr(0, kHashDigits).find_first_not_of("0123456789abcdef") !=
          std::string_view::npos ||
      name.substr(kHashDigits, 2) != "-v") {
    return false;
  }
  return name.substr(kHashDigits + 2).find_first_not_of("0123456789") ==
         std::string_view::npos;
}

// A key, or a key's tmp, as the events name it: the hash shortened, the rest
// kept. Another name is kept whole.
std::string ShortName(std::string_view name) {
  const size_t end = name.find('.', kHashDigits);
  if (!IsKey(name.substr(0, end))) return std::string(name);
  return absl::StrCat(name.substr(0, kShortDigits), name.substr(kHashDigits));
}

// A lock file of the cache root, made if missing and never removed, so that
// every open of one name is the same inode (open(2), O_CREAT). Read-only is
// enough: flock(2), DESCRIPTION, places a lock whatever the mode the file was
// opened in.
absl::StatusOr<FileDescriptor> OpenLock(const std::string &cache_root,
                                        std::string_view name) {
  return syscalls::open(absl::StrCat(cache_root, "/", name),
                        O_RDONLY | O_CREAT | O_CLOEXEC, kLockMode);
}

// The lock file's inode number, which names its lock in the events: the file
// is never unlinked, so the number is stable.
std::string Inode(const FileDescriptor &fd) {
  const absl::StatusOr<struct stat> st = syscalls::fstat(fd);
  return st.ok() ? absl::StrCat(st->st_ino) : "unreadable";
}

// The entries of the directory `dir` is open on, read through a descriptor
// of its own: getdents(2) reads on from the descriptor's position, so a
// second listing through `dir` itself would find it at the end.
absl::StatusOr<std::vector<DirectoryEntry>> ListAgain(
    const FileDescriptor &dir) {
  ASSIGN_OR_RETURN(const FileDescriptor again,
                   syscalls::openat(dir, ".", O_RDONLY | O_DIRECTORY));
  return ListDirectory(again);
}

// One nonblocking exclusive try: `got` is whether it got the lock;
// flock(2)'s EWOULDBLOCK ("the file is locked and the LOCK_NB flag was
// selected") is a busy lock, not an error. Busy skips; nothing retries.
absl::Status TryExclusive(const FileDescriptor &fd, bool &got) {
  const absl::Status locked = syscalls::flock(fd, LOCK_EX | LOCK_NB);
  got = locked.ok();
  if (locked.ok() || ErrnoOf(locked) == EWOULDBLOCK) return absl::OkStatus();
  return locked;
}

// One phase of removing the directory `name` below `parent`, by the stage
// its root's mode records, and what it leaves: a tree (whole or frozen)
// becomes partial, its root marked and one entry removed; a partial one
// becomes empty; an empty one is gone. These are the model's RemovePart
// steps and the loser's Build to partial and empty and LoserFinal, each a
// crash boundary.
absl::StatusOr<std::string_view> RemovePhase(DirFd parent,
                                             std::string_view name) {
  ASSIGN_OR_RETURN(const struct stat st,
                   syscalls::fstatat(parent, name, AT_SYMLINK_NOFOLLOW));
  if ((st.st_mode & 07777) == kEmptyMark) {
    RETURN_IF_ERROR(syscalls::unlinkat(parent, name, AT_REMOVEDIR));
    return "gone";
  }
  ASSIGN_OR_RETURN(
      const FileDescriptor dir,
      syscalls::openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW));
  if ((st.st_mode & 07777) == kPartialMark) {
    // Under the mark, which lets the owner write: a removal cut short (a
    // crash, an error) leaves the tree partial, as the model's is, until
    // the mark says empty. RemoveContents would make the root whole first.
    ASSIGN_OR_RETURN(const std::vector<DirectoryEntry> entries,
                     ListDirectory(dir));
    for (const DirectoryEntry &entry : entries) {
      RETURN_IF_ERROR(RemoveEntry(dir, entry));
    }
    RETURN_IF_ERROR(syscalls::fchmod(dir, kEmptyMark));
    return "empty";
  }
  RETURN_IF_ERROR(syscalls::fchmod(dir, kPartialMark));
  ASSIGN_OR_RETURN(const std::vector<DirectoryEntry> entries,
                   ListDirectory(dir));
  if (!entries.empty()) RETURN_IF_ERROR(RemoveEntry(dir, entries.front()));
  return "partial";
}

absl::Status Refuse(const TarEntry &entry, std::string_view why) {
  return InvalidArgumentErrorBuilder() << entry.path << ": " << why;
}

std::string Parent(std::string_view path) {
  const size_t slash = path.rfind('/');
  return std::string(slash == path.npos ? "" : path.substr(0, slash));
}

std::string_view BaseName(std::string_view path) {
  const size_t slash = path.rfind('/');
  return slash == path.npos ? path : path.substr(slash + 1);
}

struct Where {
  // The path from the root with every symlink followed ("" for the root).
  std::string path;
};

// Whether the member can be placed, and where: its type is a file, directory,
// symlink or hard link, and its name stays below the root.
absl::StatusOr<Where> Check(const TarTree &tree, const TarEntry &entry) {
  if (!absl::StrContains("0125", std::string_view(&entry.type, 1))) {
    return Refuse(entry,
                  absl::StrCat("member type '", std::string(1, entry.type),
                               "' (a device node, fifo or other "
                               "special file) cannot be placed"));
  }
  if (entry.path.starts_with('/')) return Refuse(entry, "absolute member name");
  const Resolved resolved = tree.Resolve(entry.path, false);
  if (resolved.outcome != Outcome::kOk) {
    return Refuse(entry, resolved.outcome == Outcome::kLoop
                             ? "symlink loop in the path"
                             : "the path escapes the root");
  }
  return Where{.path = resolved.path};
}

struct DirInfo {
  mode_t mode = FinalMode(kImplicitDirMode, true);
  // Seconds, or -1 for a directory the tar has no entry for.
  long long mtime = -1;
};

// Places the members of one tar below an open directory.
class Unpacker {
 public:
  Unpacker(const FileDescriptor &root, const TarTree &tree)
      : root_(root), tree_(tree) {}

  absl::Status Place(const TarEntry &entry) {
    ASSIGN_OR_RETURN(Where where, Check(tree_, entry));
    switch (entry.type) {
      case '5':
        return PlaceDirectory(entry, where);
      case '0':
        return PlaceFile(entry, where);
      case '2':
        return PlaceSymlink(entry, where);
      default:  // '1': Check admits no other type.
        return PlaceHardLink(entry, where);
    }
  }

  // The modes and times of the directories, which only now are complete.
  // Every path in `dirs_` is a directory this process made or checked, and
  // owns, below a root it holds open: the fchmod, fchmodat, futimens and
  // utimensat calls below fail (ERRORS: EPERM, EROFS, ENOENT, ENOTDIR) only
  // if another process changed the tree, and then the error is returned.
  absl::Status Finish() {
    dirs_.try_emplace("", DirInfo());
    for (const auto &[path, info] : dirs_) {
      const struct timespec times[2] = {{.tv_sec = 0, .tv_nsec = UTIME_OMIT},
                                        {.tv_sec = info.mtime, .tv_nsec = 0}};
      const struct timespec *use = info.mtime < 0 ? nullptr : times;
      if (path.empty()) {
        RETURN_IF_ERROR(syscalls::fchmod(root_, info.mode));
        if (use != nullptr) RETURN_IF_ERROR(syscalls::futimens(root_, use));
        continue;
      }
      RETURN_IF_ERROR(syscalls::fchmodat(root_, path, info.mode, 0));
      if (use != nullptr) {
        RETURN_IF_ERROR(syscalls::utimensat(root_, path, use, 0));
      }
    }
    return absl::OkStatus();
  }

 private:
  // A fresh descriptor of the directory `path` (a followed path of the tree),
  // one component at a time with O_NOFOLLOW; with `create`, a missing
  // component is made.
  absl::StatusOr<FileDescriptor> OpenOwned(std::string_view path, bool create) {
    // dup(2) ERRORS: EBADF (root_ is open) cannot happen; EMFILE (the
    // process's limit of descriptors) is returned as it is.
    ASSIGN_OR_RETURN(FileDescriptor cur, syscalls::dup(root_));
    std::string so_far;
    for (std::string_view part : absl::StrSplit(path, '/', absl::SkipEmpty())) {
      absl::StrAppend(&so_far, so_far.empty() ? "" : "/", part);
      absl::StatusOr<FileDescriptor> next =
          syscalls::openat(cur, part, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
      if (!next.ok() && create && ErrnoOf(next.status()) == ENOENT) {
        RETURN_IF_ERROR(syscalls::mkdirat(cur, part, kWorkDirMode));
        dirs_.try_emplace(so_far);
        // The directory was made by the mkdirat above, so openat(2) ERRORS
        // ENOENT, ENOTDIR, ELOOP need another process to have replaced it;
        // EMFILE, ENFILE and ENOMEM are resource limits. All are returned as
        // they are.
        next = syscalls::openat(cur, part, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
      }
      RETURN_IF_ERROR(next.status());
      cur = *std::move(next);
    }
    return cur;
  }

  // The directory `path`, kept open for the next member (tars list a
  // directory's members together), created as far as it is missing.
  absl::StatusOr<const FileDescriptor *> Directory(const std::string &path) {
    if (last_dir_ == path) return &last_fd_;
    last_dir_.reset();
    ASSIGN_OR_RETURN(last_fd_, OpenOwned(path, true));
    last_dir_ = path;
    return &last_fd_;
  }

  absl::Status PlaceDirectory(const TarEntry &entry, const Where &where) {
    if (!where.path.empty()) {
      ASSIGN_OR_RETURN(const FileDescriptor *parent,
                       Directory(Parent(where.path)));
      const absl::Status made =
          syscalls::mkdirat(*parent, BaseName(where.path), kWorkDirMode);
      if (!made.ok() && ErrnoOf(made) != EEXIST) return made;
      // An existing name must be a directory, not a file or a symlink.
      RETURN_IF_ERROR(OpenOwned(where.path, false).status());
    }
    dirs_[where.path] = {.mode = FinalMode(entry.mode, true),
                         .mtime = entry.mtime};
    return absl::OkStatus();
  }

  // Runs `make`, which creates `name` below `parent`; a name already there
  // is unlinked (a later member replaces an earlier one, but not a
  // directory) and the creation is tried once more.
  template <typename Make>
  absl::Status Create(const FileDescriptor &parent, std::string_view name,
                      Make make) {
    absl::Status made = make();
    if (!made.ok() && ErrnoOf(made) == EEXIST) {
      RETURN_IF_ERROR(syscalls::unlinkat(parent, name, 0));
      made = make();
    }
    return made;
  }

  absl::Status PlaceFile(const TarEntry &entry, const Where &where) {
    if (where.path.empty()) return Refuse(entry, "a file cannot be the root");
    ASSIGN_OR_RETURN(const FileDescriptor *parent,
                     Directory(Parent(where.path)));
    const std::string_view name = BaseName(where.path);
    absl::StatusOr<FileDescriptor> file = absl::UnknownError("not made");
    RETURN_IF_ERROR(Create(*parent, name, [&] {
      file = syscalls::openat(*parent, name,
                              O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW,
                              kWorkFileMode);
      return file.status();
    }));
    std::string_view rest = entry.data;
    while (!rest.empty()) {
      ASSIGN_OR_RETURN(size_t n,
                       syscalls::write(*file, rest.data(), rest.size()));
      // write(2) DESCRIPTION describes a return of 0 only for a count of 0,
      // and `rest` is not empty. I know of no filesystem that returns 0 for
      // a nonzero count; the page allows a partial write, so a 0 would make
      // this loop spin forever, and it is refused instead.
      if (n == 0)
        return InternalErrorBuilder() << entry.path << ": write of 0 bytes";
      rest.remove_prefix(n);
    }
    // This process created and owns the file, so fchmod(2) and futimens(2)
    // ERRORS (EPERM, EROFS, EIO) arise only if another process changes the
    // tree meanwhile (an immutable flag, a read-only remount); as in Finish,
    // they are returned as they are.
    RETURN_IF_ERROR(syscalls::fchmod(*file, FinalMode(entry.mode, false)));
    const struct timespec times[2] = {{.tv_sec = 0, .tv_nsec = UTIME_OMIT},
                                      {.tv_sec = entry.mtime, .tv_nsec = 0}};
    return syscalls::futimens(*file, times);
  }

  absl::Status PlaceSymlink(const TarEntry &entry, const Where &where) {
    if (where.path.empty())
      return Refuse(entry, "a symlink cannot be the root");
    ASSIGN_OR_RETURN(const FileDescriptor *parent,
                     Directory(Parent(where.path)));
    const std::string_view name = BaseName(where.path);
    RETURN_IF_ERROR(Create(*parent, name, [&] {
      return syscalls::symlinkat(entry.link, *parent, name);
    }));
    const struct timespec times[2] = {{.tv_sec = 0, .tv_nsec = UTIME_OMIT},
                                      {.tv_sec = entry.mtime, .tv_nsec = 0}};
    // This process created and owns the link, so utimensat(2) ERRORS (EPERM,
    // EACCES, EROFS) arise only if another process changes the tree
    // meanwhile; as in Finish, they are returned as they are.
    return syscalls::utimensat(*parent, name, times, AT_SYMLINK_NOFOLLOW);
  }

  absl::Status PlaceHardLink(const TarEntry &entry, const Where &where) {
    if (where.path.empty()) return Refuse(entry, "a link cannot be the root");
    // The name the link points at, found through the tar's symlinks like the
    // check in LinkProblems does.
    const Resolved target = tree_.Resolve(entry.link, false);
    // Ensure refused a link that is absolute, loops, escapes or names no
    // member (LinkProblems), so the target is a placed-or-later member path.
    ASSIGN_OR_RETURN(FileDescriptor source,
                     OpenOwned(Parent(target.path), false));
    ASSIGN_OR_RETURN(const FileDescriptor *parent,
                     Directory(Parent(where.path)));
    const std::string_view name = BaseName(where.path);
    return Create(*parent, name, [&] {
      return syscalls::linkat(source, BaseName(target.path), *parent, name, 0);
    });
  }

  const FileDescriptor &root_;
  const TarTree &tree_;
  // The directories made or named, by followed path, for Finish.
  std::map<std::string, DirInfo> dirs_;
  // The directory the last member was placed in.
  std::optional<std::string> last_dir_;
  FileDescriptor last_fd_;
};

}  // namespace

void RemoveTree(const std::string &path) {
  absl::StatusOr<FileDescriptor> dir =
      syscalls::open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
  if (!dir.ok()) return;
  RemoveContents(*dir).IgnoreError();
  syscalls::rmdir(path).IgnoreError();
}

absl::StatusOr<std::vector<DirectoryEntry>> ListDirectory(
    const FileDescriptor &dir) {
  std::vector<DirectoryEntry> entries;
  std::vector<char> buf(kDirentBytes);
  while (true) {
    // getdents(2) ERRORS: EBADF, EFAULT, EINVAL (buffer too small) and ENOTDIR
    // cannot happen (an open directory, a 32 KiB buffer); ENOENT is a
    // directory removed while open, which only another process can do. All
    // are returned as they are.
    ASSIGN_OR_RETURN(ssize_t n,
                     syscalls::getdents64(dir, buf.data(), buf.size()));
    if (n == 0) break;
    for (ssize_t pos = 0; pos < n;) {
      const auto *entry =
          reinterpret_cast<const syscalls::linux_dirent64 *>(buf.data() + pos);
      pos += entry->d_reclen;
      const std::string_view name(entry->d_name);
      if (name == "." || name == "..") continue;
      entries.push_back({std::string(name), entry->d_type == DT_DIR});
    }
  }
  std::sort(entries.begin(), entries.end(),
            [](const DirectoryEntry &a, const DirectoryEntry &b) {
              return a.name < b.name;
            });
  return entries;
}

Lease::Lease(const Options &options, std::string name)
    : options_(options),
      events_(options.events == nullptr ? &NoEvents() : options.events),
      name_(std::move(name)),
      key_(absl::StrCat(options.cache_root, "/", name_)),
      short_key_(ShortName(name_)) {}

Lease::Lease(Lease &&other) noexcept
    : options_(std::move(other.options_)),
      events_(other.events_),
      name_(std::move(other.name_)),
      key_(std::move(other.key_)),
      short_key_(std::move(other.short_key_)),
      shared_(std::move(other.shared_)),
      held_(std::exchange(other.held_, false)),
      sweep_(std::move(other.sweep_)),
      key_ex_(std::move(other.key_ex_)),
      ensured_(std::exchange(other.ensured_, false)),
      unreadable_(other.unreadable_) {}

Lease::~Lease() {
  if (!held_) return;
  // The model's ReleaseDependency: the line and the unlock inside the trace
  // mutex (the note, "Order of events"). flock(2) ERRORS: EBADF and EINVAL
  // cannot happen (an open descriptor, LOCK_UN); LOCK_UN does not wait, so
  // neither EINTR nor EWOULDBLOCK; the close at the end drops the lock in
  // any case.
  events_->Serialized([&] {
    if (events_->Recording()) events_->Emit("release_sh", {});
    syscalls::flock(shared_, LOCK_UN).IgnoreError();
  });
}

absl::StatusOr<Lease> Lease::Take(const Options &options) {
  ASSIGN_OR_RETURN(const std::string hash, ReadKey(options.sha256_path));
  RETURN_IF_ERROR(MakeDirectories(options.cache_root));
  Lease lease(options, absl::StrCat(hash, "-v", options.format_version));
  ASSIGN_OR_RETURN(
      lease.shared_,
      OpenLock(options.cache_root, absl::StrCat(lease.name_, kLockSuffix)));
  Events &events = *lease.events_;
  // The blocking flock(SH) cannot be inside the trace mutex (a sweep holding
  // the key exclusive needs the mutex to log its release): its effect lies
  // between these two lines (LaneRootfsTrace.tla, T_EarlySH).
  if (events.Recording()) {
    events.Emit("lock_sh_attempt", {{"k", lease.short_key_}});
  }
  // flock(2): blocks while a sweep holds the key's lock exclusive; EINTR (a
  // signal caught meanwhile) and ENOLCK are returned, not retried.
  RETURN_IF_ERROR(syscalls::flock(lease.shared_, LOCK_SH));
  lease.held_ = true;
  // AcquireSH. No crash point lies between the flock and this line.
  if (events.Recording()) {
    events.Emit("lock_sh",
                {{"k", lease.short_key_}, {"lock", Inode(lease.shared_)}});
  }
  lease.CrashPoint("lock_sh");
  return lease;
}

std::string Lease::Identity(DirFd dir, std::string_view path) {
  // statx(2): AT_EMPTY_PATH, with an empty path, "operate on the file
  // referred to by dirfd".
  const absl::StatusOr<struct statx> st = syscalls::statx(
      dir, path, path.empty() ? AT_EMPTY_PATH : AT_SYMLINK_NOFOLLOW,
      STATX_INO | STATX_BTIME);
  if (!st.ok() && ErrnoOf(st.status()) == ENOENT) return "0";
  // An identity that cannot be read is one no other line names, so the
  // trace is rejected where it matters rather than matched by accident.
  if (!st.ok() || (st->stx_mask & STATX_BTIME) == 0) {
    return absl::StrCat("unreadable-", ++unreadable_);
  }
  return absl::StrCat(
      st->stx_ino, ".",
      st->stx_btime.tv_sec * kNanosPerSecond + st->stx_btime.tv_nsec);
}

std::string Lease::Identity(const FileDescriptor &fd) {
  return Identity(fd, "");
}

void Lease::CrashPoint(std::string_view point) {
  events_->CrashPoint(point, [&] {
    for (FileDescriptor *fd : {&shared_, &sweep_, &key_ex_}) {
      if (fd->valid()) fd->Close().IgnoreError();
    }
    held_ = false;
  });
}

absl::StatusOr<std::string> Lease::Ensure() {
  if (!held_) return absl::FailedPreconditionError("the lease is not held");
  Events &events = *events_;
  const bool recording = events.Recording();

  // A tree that is there is not extracted again, and its tar is not read.
  // Probe: inside the trace mutex, as a publish of another lane is.
  absl::StatusOr<struct stat> found = absl::UnknownError("not probed");
  events.Serialized([&] {
    found = syscalls::fstatat(DirFd::Cwd(), key_, AT_SYMLINK_NOFOLLOW);
    if (recording) {
      events.Emit("ensure_probe",
                  {{"k", short_key_},
                   {"tree", found.ok() ? Identity(DirFd::Cwd(), key_) : "0"}});
    }
  });
  CrashPoint("probe");
  if (found.ok()) {
    if (!S_ISDIR(found->st_mode)) {
      return InvalidArgumentErrorBuilder() << key_ << " is not a directory";
    }
    return Use();
  }
  if (ErrnoOf(found.status()) != ENOENT) return found.status();

  const std::string hash(name_.substr(0, kHashDigits));
  ASSIGN_OR_RETURN(const std::string tar, ReadFile(options_.tar_path));
  const std::string actual = sha256::Hex(tar);
  if (actual != hash) {
    return InvalidArgumentErrorBuilder()
           << options_.tar_path << " has sha256 " << actual
           << ", which differs from " << hash << " in " << options_.sha256_path;
  }
  ASSIGN_OR_RETURN(const std::vector<TarEntry> entries, tar_tree::ReadTar(tar));
  const std::vector<std::string> problems = tar_tree::LinkProblems(entries);
  if (!problems.empty()) {
    return InvalidArgumentErrorBuilder()
           << "links of " << options_.tar_path
           << " leave the tree: " << absl::StrJoin(problems, "; ");
  }
  const TarTree tree(entries);
  for (const TarEntry &entry : entries) {
    RETURN_IF_ERROR(Check(tree, entry).status());
  }

  const std::string tmp = absl::StrCat(key_, kTmpInfix, syscalls::getpid());
  // A tmp of this pid is a crashed run's that had it: no live process has
  // the pid, and no sweep retires it while this lease holds the key. The
  // model has no step for its removal (lane_rootfs_sweep_lock.tla, Crash:
  // "Restart/own-PID stale-tmp cleanup is not modeled"), so its event is
  // one the checker cannot take, and a trace with it is rejected.
  if (recording &&
      syscalls::fstatat(DirFd::Cwd(), tmp, AT_SYMLINK_NOFOLLOW).ok()) {
    events.Emit("stale_tmp", {{"e", ShortName(BaseName(tmp))},
                              {"tree", Identity(DirFd::Cwd(), tmp)}});
  }
  RemoveTree(tmp);
  RETURN_IF_ERROR(syscalls::mkdir(tmp, kWorkDirMode));

  // The root is a directory mkdir made a line above with mode 0700, owned by
  // this process: open(2) ERRORS EACCES, ENOENT, ENOTDIR, ELOOP need another
  // process to have replaced it; EMFILE, ENFILE and ENOMEM are resource
  // limits. All are returned as they are. The stages are the model's
  // crash boundaries (TmpMkdir, then Build to partial, whole and frozen),
  // each recorded on the root's mode (kEmptyMark, kPartialMark, then a mode
  // without the sticky bit) so that whoever removes the tree after a crash
  // knows how far it got.
  std::string id;
  absl::Status built = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor root,
                     syscalls::open(tmp, O_RDONLY | O_DIRECTORY | O_NOFOLLOW));
    RETURN_IF_ERROR(syscalls::fchmod(root, kEmptyMark));
    if (recording) {
      id = Identity(root);
      events.Emit("extract_mkdir", {{"tree", id}});
    }
    CrashPoint("extract_mkdir");
    const auto stage = [&](mode_t mode, std::string_view value,
                           std::string_view point) -> absl::Status {
      RETURN_IF_ERROR(syscalls::fchmod(root, mode));
      if (recording) {
        events.Emit("extract", {{"value", std::string(value)}, {"tree", id}});
      }
      CrashPoint(point);
      return absl::OkStatus();
    };
    Unpacker unpacker(root, tree);
    bool first = true;
    for (const TarEntry &entry : entries) {
      RETURN_IF_ERROR(unpacker.Place(entry));
      if (first) {
        RETURN_IF_ERROR(stage(kPartialMark, "partial", "extract_partial"));
      }
      first = false;
    }
    // A tar without members is partial and whole at once.
    if (first) {
      RETURN_IF_ERROR(stage(kPartialMark, "partial", "extract_partial"));
    }
    RETURN_IF_ERROR(stage(kWorkDirMode, "whole", "extract_whole"));
    RETURN_IF_ERROR(unpacker.Finish());
    if (recording) {
      events.Emit("extract", {{"value", "frozen"}, {"tree", id}});
    }
    // Also the crash point before the rename (never one inside it).
    CrashPoint("extract_frozen");
    return absl::OkStatus();
  }();
  if (!built.ok()) {
    RemoveTree(tmp);
    return built;
  }

  // The tree is already read-only: the rename of a directory within one parent
  // needs no write permission on it (rename(2), EACCES), so a crash after the
  // rename never leaves a writable tree under the key. RENAME_NOREPLACE makes
  // an existing key EEXIST (renameat2(2)), where plain rename would replace an
  // empty directory. Inside the trace mutex, as a probe of another lane is.
  absl::Status renamed;
  events.Serialized([&] {
    renamed = syscalls::renameat2(DirFd::Cwd(), tmp, DirFd::Cwd(), key_,
                                  RENAME_NOREPLACE);
    if (!recording) return;
    if (renamed.ok()) {
      events.Emit("rename_publish", {{"res", "success"}, {"tree", id}});
    } else if (ErrnoOf(renamed) == EEXIST) {
      // The winner's tree: no sweep can retire it while this lease holds
      // the key.
      events.Emit("rename_publish",
                  {{"res", "EEXIST"}, {"tree", Identity(DirFd::Cwd(), key_)}});
    } else {
      events.Emit("rename_publish",
                  {{"res", ErrnoToErrorName(ErrnoOf(renamed))}, {"tree", "0"}});
    }
  });
  CrashPoint("publish");
  if (renamed.ok()) return Use();
  // Another extractor won: its tree is the one wanted. Any other renameat2(2)
  // error is returned: tmp and key are in one directory of one filesystem
  // (no EXDEV), the names fit (key is tmp without its suffix), and the cache
  // root was writable a moment ago; EINVAL (a filesystem without
  // RENAME_NOREPLACE) and EIO have no cause a test can make here.
  if (ErrnoOf(renamed) != EEXIST) {
    RemoveTree(tmp);
    return renamed;
  }
  // The loser's own tmp, removed in the model's phases (Build to partial and
  // empty, then LoserFinal). Best effort as RemoveTree is: the tree the
  // caller wants is the winner's.
  if (const absl::Status removed = RemoveOwnTmp(tmp, id); !removed.ok()) {
    RemoveTree(tmp);
  }
  return Use();
}

absl::Status Lease::RemoveOwnTmp(const std::string &tmp,
                                 const std::string &tree) {
  for (const auto &[want, point] :
       {std::pair{"partial", "loser_partial"}, {"empty", "loser_empty"}}) {
    ASSIGN_OR_RETURN(const std::string_view left,
                     RemovePhase(DirFd::Cwd(), tmp));
    if (left != want) {
      return InternalErrorBuilder()
             << tmp << ": its removal left it " << left << ", not " << want;
    }
    if (events_->Recording()) {
      events_->Emit("loser_extract", {{"value", want}, {"tree", tree}});
    }
    CrashPoint(point);
  }
  ASSIGN_OR_RETURN(const std::string_view left, RemovePhase(DirFd::Cwd(), tmp));
  if (left != "gone") {
    return InternalErrorBuilder() << tmp << ": not removed but " << left;
  }
  if (events_->Recording()) {
    events_->Emit("loser_remove_final", {{"tree", tree}});
  }
  CrashPoint("loser_final");
  return absl::OkStatus();
}

absl::StatusOr<std::string> Lease::Use() {
  // Use: the tree the caller gets; held under the key's shared lock, it is
  // the key's until the lease goes.
  if (events_->Recording()) {
    events_->Emit("use", {{"tree", Identity(DirFd::Cwd(), key_)}});
  }
  ensured_ = true;
  CrashPoint("use");
  return key_;
}

absl::Status Lease::Sweep() {
  if (!ensured_) {
    return absl::FailedPreconditionError("a sweep comes after an ensure");
  }
  Events &events = *events_;
  const std::string &cache = options_.cache_root;
  ASSIGN_OR_RETURN(sweep_, OpenLock(cache, kSweepLock));
  // TryGlobal: one nonblocking try, inside the trace mutex.
  bool got = false;
  absl::Status tried;
  events.Serialized([&] {
    if (events.Has(Fault::kNoGlobalLock)) {
      got = true;
    } else {
      tried = TryExclusive(sweep_, got);
    }
    if (tried.ok() && events.Recording()) {
      events.Emit("lock_ex_try", {{"scope", "sweep"},
                                  {"lock", Inode(sweep_)},
                                  {"got", got ? "true" : "false", true}});
    }
  });
  if (!tried.ok() || !got) {
    sweep_.Close().IgnoreError();
    return tried;
  }
  CrashPoint("global");
  // open(2) ERRORS: the cache root is a directory this lease made or found
  // (Take); EMFILE, ENFILE and ENOMEM are resource limits, returned.
  absl::Status swept = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor root,
                     syscalls::open(cache, O_RDONLY | O_DIRECTORY));
    return SweepHeld(root);
  }();
  // UnlockGlobal, last: the line and the unlock inside the mutex.
  events.Serialized([&] {
    if (events.Recording()) events.Emit("release_ex", {{"scope", "sweep"}});
    syscalls::flock(sweep_, LOCK_UN).IgnoreError();
  });
  sweep_.Close().IgnoreError();
  return swept;
}

absl::Status Lease::SweepHeld(const FileDescriptor &root) {
  Events &events = *events_;
  // Under the sweep lock no other sweeper creates, fills or removes trash:
  // every trash directory there is was left by a crashed sweep (OpenOld).
  ASSIGN_OR_RETURN(const std::vector<DirectoryEntry> names, ListAgain(root));
  for (const DirectoryEntry &entry : names) {
    if (entry.name.starts_with(kTrashPrefix)) {
      RETURN_IF_ERROR(RemoveTrash(root, entry.name));
    }
  }
  if (events.Recording()) events.Emit("old_trash_done", {});
  CrashPoint("old_trash_done");

  // CreateTrash: a fresh directory under a name no entry has (mkdtemp(3):
  // "the directory name unique", made with permissions 0700). Its failure
  // ends the sweep (CreateTrashFail), and is returned.
  absl::StatusOr<std::string> made = syscalls::mkdtemp(
      absl::StrCat(options_.cache_root, "/", kTrashPrefix, "XXXXXX"));
  if (!made.ok()) {
    if (events.Recording()) {
      events.Emit("mkdtemp", {{"res", "error_return"}});
    }
    return made.status();
  }
  const std::string trash(BaseName(*made));
  if (events.Recording()) {
    events.Emit(
        "mkdtemp",
        {{"res", "success"}, {"p", trash}, {"c", Identity(root, trash)}});
  }
  CrashPoint("mkdtemp");

  // Every key, its own included: a key is a lock file's name (README-lane-
  // rootfs-sweep-lock.md: the keys are all there from the start).
  for (const DirectoryEntry &entry : names) {
    if (entry.name.ends_with(kLockSuffix)) {
      const std::string key =
          entry.name.substr(0, entry.name.size() - kLockSuffix.size());
      if (IsKey(key)) RETURN_IF_ERROR(TryKey(root, key, trash));
    }
  }
  if (events.Recording()) events.Emit("pass_done", {});
  CrashPoint("pass_done");
  RETURN_IF_ERROR(RemoveTrash(root, trash));
  if (events.Recording()) events.Emit("own_trash_done", {});
  CrashPoint("own_trash_done");
  return absl::OkStatus();
}

absl::Status Lease::TryKey(const FileDescriptor &root, const std::string &key,
                           const std::string &trash) {
  Events &events = *events_;
  // Another open of the lock file than the lease's: this lease's own shared
  // lock makes the try of its key busy (flock(2): separate opens "are
  // treated independently").
  ASSIGN_OR_RETURN(
      key_ex_, OpenLock(options_.cache_root, absl::StrCat(key, kLockSuffix)));
  bool got = false;
  absl::Status tried;
  events.Serialized([&] {
    if (events.Has(Fault::kNoKeyLock)) {
      got = true;
    } else {
      tried = TryExclusive(key_ex_, got);
    }
    if (tried.ok() && events.Recording()) {
      events.Emit("lock_ex_try", {{"scope", "key"},
                                  {"k", ShortName(key)},
                                  {"lock", Inode(key_ex_)},
                                  {"got", got ? "true" : "false", true}});
    }
  });
  if (!tried.ok() || !got) {
    key_ex_.Close().IgnoreError();
    return tried;
  }
  CrashPoint("key_try");
  // Under the key's exclusive lock no lane holds the key and no extractor
  // works on it, so what is listed now is all there is: the key, which is
  // tried even when absent (ENOENT), and each tmp of it.
  absl::Status retired = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(const std::vector<DirectoryEntry> names, ListAgain(root));
    RETURN_IF_ERROR(Retire(root, key, trash));
    const std::string tmp = key + std::string(kTmpInfix);
    for (const DirectoryEntry &entry : names) {
      if (entry.name.starts_with(tmp)) {
        RETURN_IF_ERROR(Retire(root, entry.name, trash));
      }
    }
    return absl::OkStatus();
  }();
  if (retired.ok()) {
    if (events.Recording()) events.Emit("retire_done", {});
    CrashPoint("retire_done");
  }
  // UnlockKey: the line and the unlock inside the mutex.
  events.Serialized([&] {
    if (events.Recording()) {
      events.Emit("release_ex", {{"scope", "key"}, {"k", ShortName(key)}});
    }
    syscalls::flock(key_ex_, LOCK_UN).IgnoreError();
  });
  key_ex_.Close().IgnoreError();
  CrashPoint("release_key");
  return retired;
}

absl::Status Lease::Retire(const FileDescriptor &root, const std::string &entry,
                           const std::string &trash) {
  Events &events = *events_;
  const std::string to = absl::StrCat(trash, "/", entry);
  absl::Status renamed;
  events.Serialized([&] {
    // A published tree's directory has no write bit, and moving a directory
    // to another parent needs one (rename(2), EACCES: "needed to update the
    // .. entry"; Linux checks it for any caller without CAP_DAC_OVERRIDE,
    // fs/namei.c, vfs_rename). The owner adds it; no lane can see the tree
    // under the key's exclusive lock.
    const absl::StatusOr<struct stat> st =
        syscalls::fstatat(root, entry, AT_SYMLINK_NOFOLLOW);
    if (st.ok() && S_ISDIR(st->st_mode) && (st->st_mode & S_IWUSR) == 0) {
      renamed =
          syscalls::fchmodat(root, entry, (st->st_mode & 07777) | S_IWUSR, 0);
    }
    // Plain rename, by the full basename: the model's Retire has no
    // collision guard. The destination is in a trash directory this sweep
    // just made, and the names of one sweep are distinct, so an occupied
    // destination (ENOTEMPTY) is not reachable; it is returned like any
    // other error.
    if (renamed.ok()) renamed = syscalls::renameat2(root, entry, root, to, 0);
    if (!events.Recording()) return;
    const std::string e = ShortName(entry);
    if (renamed.ok()) {
      events.Emit("retire", {{"e", e},
                             {"res", "success"},
                             {"c", Identity(root, trash)},
                             {"tree", Identity(root, to)}});
    } else if (ErrnoOf(renamed) == ENOENT) {
      events.Emit("retire", {{"e", e}, {"res", "ENOENT"}});
    } else {
      events.Emit("retire", {{"e", e},
                             {"res", ErrnoToErrorName(ErrnoOf(renamed))},
                             {"c", Identity(root, trash)}});
    }
  });
  CrashPoint("retire");
  // An absent key or tmp is recorded and not retried
  // (README-lane-rootfs-sweep-lock.md, "Enumeration, errors and crashes").
  if (renamed.ok() || ErrnoOf(renamed) == ENOENT) return absl::OkStatus();
  return renamed;
}

absl::Status Lease::RemoveTrash(const FileDescriptor &root,
                                const std::string &trash) {
  Events &events = *events_;
  // OpenTrash: removal works on the directory it opened; the final rmdir
  // resolves the name again (the model's RmdirTrash).
  absl::StatusOr<FileDescriptor> dir =
      syscalls::openat(root, trash, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
  // Only the sweep lock's holder removes a trash directory (a crashed sweep's
  // leftover is listed under it), so the name is there: any error, ENOENT
  // included, is returned.
  const std::string c = dir.ok() && events.Recording() ? Identity(*dir) : "0";
  if (events.Recording()) {
    events.Emit("remove_trash_open", {{"p", trash}, {"c", c}});
  }
  CrashPoint("trash_open");
  if (!dir.ok()) return dir.status();
  ASSIGN_OR_RETURN(const std::vector<DirectoryEntry> children,
                   ListDirectory(*dir));
  for (const DirectoryEntry &child : children) {
    const std::string tree =
        events.Recording() ? Identity(*dir, child.name) : "";
    // Each phase takes the child one step towards gone (a tree, then
    // partial, then empty: RemovePhase), so this ends after three.
    std::string_view left;
    do {
      ASSIGN_OR_RETURN(left, RemovePhase(*dir, child.name));
      if (events.Recording()) {
        events.Emit("remove_trash_child", {{"c", c},
                                           {"e", ShortName(child.name)},
                                           {"tree", tree},
                                           {"value", std::string(left)}});
      }
      CrashPoint("trash_child");
    } while (left != "gone");
  }
  const absl::Status removed = syscalls::unlinkat(root, trash, AT_REMOVEDIR);
  if (events.Recording()) {
    const std::string res =
        removed.ok() ? "success" : ErrnoToErrorName(ErrnoOf(removed));
    if (ErrnoOf(removed) == ENOENT) {
      events.Emit("remove_trash_rmdir", {{"p", trash}, {"res", res}});
    } else {
      events.Emit("remove_trash_rmdir", {{"p", trash}, {"res", res}, {"c", c}});
    }
  }
  CrashPoint("trash_rmdir");
  return removed;
}

absl::StatusOr<std::string> Ensure(const Options &options) {
  ASSIGN_OR_RETURN(Lease lease, Lease::Take(options));
  return lease.Ensure();
}

}  // namespace dcfs::lane_rootfs
