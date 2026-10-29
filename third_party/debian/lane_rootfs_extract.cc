// SPDX-License-Identifier: MIT
// The design is docs/plan/notes/lane-rootfs-wiring-2026-10-28.md, sections 1
// and 7 (read from the branch step-F207-wire). The tar is read by tar_tree.h;
// the placing below follows TarTree::Resolve, so a symlink of the tar is
// followed inside the extraction root and an absolute target starts at it.
#include "third_party/debian/lane_rootfs_extract.h"

#include <dirent.h>
#include <fcntl.h>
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

// Removes what is below `dir`, an open directory, without following a symlink
// and making a directory writable first (the tree is read-only).
absl::Status RemoveContents(const FileDescriptor &dir) {
  RETURN_IF_ERROR(syscalls::fchmod(dir, kWorkDirMode));
  ASSIGN_OR_RETURN(std::vector<DirectoryEntry> names, ListDirectory(dir));
  for (const auto &[name, directory] : names) {
    if (!directory) {
      RETURN_IF_ERROR(syscalls::unlinkat(dir, name, 0));
      continue;
    }
    // The d_type said directory a moment ago; openat(2) ERRORS: ENOTDIR,
    // ELOOP, ENOENT need another process to have swapped the name since;
    // EMFILE, ENFILE and ENOMEM are resource limits. All are returned as
    // they are.
    ASSIGN_OR_RETURN(
        FileDescriptor child,
        syscalls::openat(dir, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW));
    RETURN_IF_ERROR(RemoveContents(child));
    RETURN_IF_ERROR(syscalls::unlinkat(dir, name, AT_REMOVEDIR));
  }
  return absl::OkStatus();
}

// Removes the tree at `path` if there is one. Best effort: a failure here
// never hides the error that led to it.
void RemoveTree(const std::string &path) {
  absl::StatusOr<FileDescriptor> dir =
      syscalls::open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
  if (!dir.ok()) return;
  RemoveContents(*dir).IgnoreError();
  syscalls::rmdir(path).IgnoreError();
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

absl::StatusOr<std::string> Ensure(const Options &options) {
  ASSIGN_OR_RETURN(const std::string hash, ReadKey(options.sha256_path));
  const std::string key =
      absl::StrCat(options.cache_root, "/", hash, "-v", options.format_version);

  // A tree that is there is not extracted again, and its tar is not read.
  const absl::StatusOr<struct stat> found =
      syscalls::fstatat(DirFd::Cwd(), key, AT_SYMLINK_NOFOLLOW);
  if (found.ok()) {
    if (!S_ISDIR(found->st_mode)) {
      return InvalidArgumentErrorBuilder() << key << " is not a directory";
    }
    return key;
  }
  if (ErrnoOf(found.status()) != ENOENT) return found.status();

  ASSIGN_OR_RETURN(const std::string tar, ReadFile(options.tar_path));
  const std::string actual = sha256::Hex(tar);
  if (actual != hash) {
    return InvalidArgumentErrorBuilder()
           << options.tar_path << " has sha256 " << actual << ", which differs "
           << "from " << hash << " in " << options.sha256_path;
  }
  ASSIGN_OR_RETURN(const std::vector<TarEntry> entries, tar_tree::ReadTar(tar));
  const std::vector<std::string> problems = tar_tree::LinkProblems(entries);
  if (!problems.empty()) {
    return InvalidArgumentErrorBuilder()
           << "links of " << options.tar_path
           << " leave the tree: " << absl::StrJoin(problems, "; ");
  }
  const TarTree tree(entries);
  for (const TarEntry &entry : entries) {
    RETURN_IF_ERROR(Check(tree, entry).status());
  }

  RETURN_IF_ERROR(MakeDirectories(options.cache_root));
  const std::string tmp = absl::StrCat(key, ".tmp.", syscalls::getpid());
  RemoveTree(tmp);
  RETURN_IF_ERROR(syscalls::mkdir(tmp, kWorkDirMode));

  // The root is a directory mkdir made a line above with mode 0700, owned by
  // this process: open(2) ERRORS EACCES, ENOENT, ENOTDIR, ELOOP need another
  // process to have replaced it; EMFILE, ENFILE and ENOMEM are resource
  // limits. All are returned as they are.
  absl::Status built = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(FileDescriptor root,
                     syscalls::open(tmp, O_RDONLY | O_DIRECTORY | O_NOFOLLOW));
    Unpacker unpacker(root, tree);
    for (const TarEntry &entry : entries) {
      RETURN_IF_ERROR(unpacker.Place(entry));
    }
    return unpacker.Finish();
  }();
  if (!built.ok()) {
    RemoveTree(tmp);
    return built;
  }

  // The tree is already read-only: the rename of a directory within one parent
  // needs no write permission on it (rename(2), EACCES), so a crash after the
  // rename never leaves a writable tree under the key. RENAME_NOREPLACE makes
  // an existing key EEXIST (renameat2(2)), where plain rename would replace an
  // empty directory.
  const absl::Status renamed = syscalls::renameat2(
      DirFd::Cwd(), tmp, DirFd::Cwd(), key, RENAME_NOREPLACE);
  if (renamed.ok()) return key;
  RemoveTree(tmp);
  // Another extractor won: its tree is the one wanted. Any other renameat2(2)
  // error is returned: tmp and key are in one directory of one filesystem
  // (no EXDEV), the names fit (key is tmp without its suffix), and the cache
  // root was writable a moment ago; EINVAL (a filesystem without
  // RENAME_NOREPLACE) and EIO have no cause a test can make here.
  if (ErrnoOf(renamed) == EEXIST) return key;
  return renamed;
}

}  // namespace dcfs::lane_rootfs
