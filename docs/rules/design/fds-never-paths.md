---
id: rule-fds-never-paths
kind: local
mechanized: none
audience: [author, correctness]
strength: rule
section: fds-never-paths
order: 10
layout: block
title: File descriptors and handles, never paths
index: code
index_order: 120
index_with: no-paths-after-startup
---

After startup the daemon holds no path strings. This is what makes
mounting dcfs over the directory it caches a supported configuration: once
the mount covers the path, the path leads back into dcfs.

1. At startup, before mounting, SOURCE and `dcfs.cache_db` are
   opened by path once. The submount check reads SOURCE's path and
   `/proc/self/mountinfo` in the same window; it is a policy decision that
   identity never depends on. `/proc/sys/kernel/random/boot_id` is read
   once too.
2. Backing filesystems are reached through one **mount fd** per device id
   (`MountFds`). It must be a real directory descriptor (`O_RDONLY |
   O_DIRECTORY`), not `O_PATH`: `open_by_handle_at` resolves its mount fd
   argument through the kernel's non-raw fd lookup (`fs/fhandle.c`,
   `get_path_from_fd()`), which rejects `O_PATH` descriptors with `EBADF`.
   The source's mount fd is the descriptor `main.cc` opened on
   SOURCE.
3. Objects are reopened from their stored handles with
   `open_by_handle_at(mount_fd, handle, flags)` (`FileHandle::Open`,
   wrapped by `backing::OpenNode`, which also verifies identity). The root
   is reached through the mount fd itself (`openat(mount_fd, ".")`).
4. Children are reached with `openat(dir_fd, name, ...)`, never a joined
   path. Everything else uses `*at` calls on descriptors: `statx` with
   `AT_EMPTY_PATH`, `readlinkat`, `linkat` with `AT_EMPTY_PATH`,
   `renameat2`, `unlinkat`, `mkdirat`, `mknodat`, `symlinkat`.
5. Where a syscall rejects `O_PATH` descriptors (`fgetxattr`, `fchmod`,
   `FS_IOC_GETVERSION`), dcfs reopens the descriptor through its
   `/proc/self/fd/N` magic link, for regular files and directories only.
   For symlinks and special files it uses the path-based `*xattr` and
   `fchmodat` calls on the same magic link. These are derived from a
   descriptor, not from a stored path.
6. Handles are stored serialized with their device id and are the only
   durable reference to a backing object.
