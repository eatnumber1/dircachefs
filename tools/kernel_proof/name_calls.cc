// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
#include "tools/kernel_proof/name_calls.h"

#include <fcntl.h>
#include <linux/fs.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>

namespace dcfs {
namespace {

bool IsDirectory(const NamedObject &object) {
  return object.kind == NamedKind::kDirectory;
}

NamedObject &DirectoryOf(NameTree &tree, size_t name) {
  return tree.objects[tree.directory[name]];
}

// The name, which held nothing, holds `object`. A directory is a link more to
// the one that it is in, by its "..".
void Enter(NameTree &tree, size_t name, size_t object) {
  NamedObject &directory = DirectoryOf(tree, name);
  tree.holds[name] = object;
  ++directory.names;
  if (IsDirectory(tree.objects[object])) ++directory.links;
}

// The name holds nothing any more, and its object is as it was.
void Leave(NameTree &tree, size_t name) {
  NamedObject &directory = DirectoryOf(tree, name);
  if (IsDirectory(tree.objects[tree.holds[name]])) --directory.links;
  --directory.names;
  tree.holds[name] = kNothing;
}

// The name holds nothing any more, and its object has a link less; a directory,
// none.
void Remove(NameTree &tree, size_t name) {
  NamedObject &object = tree.objects[tree.holds[name]];
  Leave(tree, name);
  object.links = IsDirectory(object) ? 0 : object.links - 1;
}

// Each name holds what the other one held.
void Exchange(NameTree &tree, size_t from, size_t to) {
  size_t source = tree.holds[from];
  size_t target = tree.holds[to];
  Leave(tree, from);
  Leave(tree, to);
  Enter(tree, from, target);
  Enter(tree, to, source);
}

// fs/namei.c:filename_create: no name is made where there is one, or in a
// directory that was removed.
int64_t MayEnter(NameTree &tree, size_t name) {
  if (tree.holds[name] != kNothing) return -EEXIST;
  if (DirectoryOf(tree, name).links == 0) return -ENOENT;
  return 0;
}

// fs/namei.c:may_delete: whether an object may go for a directory, or as one,
// or for what is none.
int64_t MayGo(const NamedObject &object, bool as_directory) {
  if (as_directory && !IsDirectory(object)) return -ENOTDIR;
  if (!as_directory && IsDirectory(object)) return -EISDIR;
  return 0;
}

// fs/namei.c:do_renameat2: which flags it takes.
int64_t MayTake(uint32_t flags) {
  constexpr uint32_t kKnown =
      RENAME_NOREPLACE | RENAME_EXCHANGE | RENAME_WHITEOUT;
  bool exchange = (flags & RENAME_EXCHANGE) != 0;
  if ((flags & ~kKnown) != 0) return -EINVAL;
  if (exchange && flags != RENAME_EXCHANGE) return -EINVAL;
  return 0;
}

// fs/namei.c:do_renameat2 (filename_renameat2 from 7.0 on), before it asks the
// file system: whether each name holds something or nothing, as it must, and
// neither is above the other.
int64_t MayRename(NameTree &tree, size_t from, size_t to, uint32_t flags) {
  bool exchange = (flags & RENAME_EXCHANGE) != 0;
  size_t source = tree.holds[from];
  size_t target = tree.holds[to];
  if (source == kNothing) return -ENOENT;
  if (target == kNothing) {
    if (exchange || DirectoryOf(tree, to).links == 0) return -ENOENT;
  } else if ((flags & RENAME_NOREPLACE) != 0) {
    return -EEXIST;
  }
  if (tree.directory[to] == source) return -EINVAL;
  if (target != kNothing && tree.directory[from] == target) {
    return exchange ? -EINVAL : -ENOTEMPTY;
  }
  return 0;
}

}  // namespace

// fs/namei.c:do_renameat2 and vfs_rename, and of the file system
// fs/libfs.c:simple_rename
int64_t KernelRenameAt(NameTree &tree, size_t from, size_t to, uint32_t flags,
                       int64_t refusal) {
  bool exchange = (flags & RENAME_EXCHANGE) != 0;
  bool whiteout = (flags & RENAME_WHITEOUT) != 0;
  int64_t refused = MayTake(flags);
  if (refused != 0) return refused;
  if (refusal != 0) return refusal;
  refused = MayRename(tree, from, to, flags);
  if (refused != 0) return refused;

  size_t source = tree.holds[from];
  size_t target = tree.holds[to];
  // Two names of one object, or one name: done, with nothing to do.
  if (source == target) return 0;
  if (exchange) {
    Exchange(tree, from, to);
    return 0;
  }
  if (target != kNothing) {
    refused = MayGo(tree.objects[target], IsDirectory(tree.objects[source]));
    if (refused != 0) return refused;
  }
  if (whiteout && !tree.makes_whiteouts) return -EINVAL;
  if (target != kNothing) {
    if (tree.objects[target].names != 0) return -tree.full_target_errno;
    Remove(tree, to);
  }
  Leave(tree, from);
  Enter(tree, to, source);
  if (whiteout) {
    tree.objects[kMadeObject] = {
        .kind = NamedKind::kWhiteout, .links = 1, .names = 0};
    Enter(tree, from, kMadeObject);
  }
  return 0;
}

// fs/namei.c:do_linkat and vfs_link, and fs/libfs.c:simple_link
int64_t KernelLinkAt(NameTree &tree, size_t object, size_t to,
                     int64_t refusal) {
  if (refusal != 0) return refusal;
  int64_t refused = MayEnter(tree, to);
  if (refused != 0) return refused;
  if (IsDirectory(tree.objects[object])) return -EPERM;
  if (tree.objects[object].links == 0) return -ENOENT;
  ++tree.objects[object].links;
  Enter(tree, to, object);
  return 0;
}

// fs/namei.c:do_mknodat, do_mkdirat and do_symlinkat, and fs/ramfs/inode.c
int64_t KernelMakeAt(NameTree &tree, size_t name, NamedKind kind,
                     int64_t refusal) {
  if (refusal != 0) return refusal;
  int64_t refused = MayEnter(tree, name);
  if (refused != 0) return refused;
  tree.objects[kMadeObject] = {.kind = kind,
                               .links = kind == NamedKind::kDirectory ? 2U : 1U,
                               .names = 0};
  Enter(tree, name, kMadeObject);
  return 0;
}

// fs/open.c:build_open_flags, fs/namei.c:lookup_open and do_open, and
// fs/open.c:do_dentry_open
int64_t KernelCreateAt(NameTree &tree, size_t name, uint32_t flags,
                       int64_t refusal) {
  // O_TMPFILE is O_DIRECTORY and a bit that means nothing without it.
  if ((flags & O_TMPFILE) != 0) return -EINVAL;
  if (refusal != 0) return refusal;
  if (DirectoryOf(tree, name).links == 0) return -ENOENT;
  bool makes = tree.holds[name] == kNothing;
  if (makes) {
    tree.objects[kMadeObject] = {
        .kind = NamedKind::kFile, .links = 1, .names = 0};
    Enter(tree, name, kMadeObject);
  } else {
    const NamedObject &object = tree.objects[tree.holds[name]];
    if ((flags & O_EXCL) != 0) return -EEXIST;
    if (IsDirectory(object)) return -EISDIR;
    if (object.kind == NamedKind::kSymlink) return -ELOOP;
  }
  // What was made stays, though the caller is told of an error.
  if ((flags & O_DIRECT) != 0 && !tree.opens_direct) return -EINVAL;
  return static_cast<int64_t>(tree.holds[name]);
}

// fs/namei.c:SYSCALL_DEFINE3(unlinkat), do_unlinkat and do_rmdir, and
// fs/libfs.c:simple_unlink and simple_rmdir
int64_t KernelUnlinkAt(NameTree &tree, size_t name, uint32_t flags,
                       int64_t refusal) {
  if ((flags & ~uint32_t{AT_REMOVEDIR}) != 0) return -EINVAL;
  if (refusal != 0) return refusal;
  size_t object = tree.holds[name];
  if (object == kNothing) return -ENOENT;
  int64_t refused = MayGo(tree.objects[object], (flags & AT_REMOVEDIR) != 0);
  if (refused != 0) return refused;
  if (tree.objects[object].names != 0) return -ENOTEMPTY;
  Remove(tree, name);
  return 0;
}

}  // namespace dcfs
