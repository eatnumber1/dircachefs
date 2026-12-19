---
id: rule-fds-never-paths
kind: local
mechanized: [repo_shape:fds_never_paths, //test/qemu:fds_never_paths_test]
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
   opened by path once, and SOURCE's mount is cloned (`CloneSource`).
   `/proc/self/mountinfo` is read in the same window, for whether SOURCE's
   own mount went read-only by itself and for its stack depth
   (`dcfs/mounts_below.h`). `/proc/sys/kernel/random/boot_id` is read
   once too. procfs's root (`ProcDir`, refused unless it is the
   daemon's own pid namespace's), the lock directory `/run/dcfs` and
   `/dev/null` are opened then, and the daemon reaches its callers' and
   its own `/proc`
   files and its lock file with `*at` calls on them (russ, 2026-12-11:
   "FDs only.").
2. Backing filesystems are reached through one **mount fd** per device id
   (`MountFds`). It must be a real directory descriptor (`O_RDONLY |
   O_DIRECTORY`), not `O_PATH`: `open_by_handle_at` resolves its mount fd
   argument through the kernel's non-raw fd lookup (`fs/fhandle.c`,
   `get_path_from_fd()`), which rejects `O_PATH` descriptors with `EBADF`.
   The source's mount fd is the root of the clone of SOURCE's mount
   (`CloneSource`, `dcfs/clone_source.h`).
3. Objects are reopened from their stored handles with
   `open_by_handle_at(mount_fd, handle, flags)` (`FileHandle::Open`,
   wrapped by `OpenNode`, which also verifies identity). The root
   is reached through the mount fd itself (`openat(mount_fd, ".")`).
4. Children are reached with `openat(dir_fd, name, ...)`, never a joined
   path. Everything else uses `*at` calls on descriptors: `statx` with
   `AT_EMPTY_PATH`, `readlinkat`, `linkat` with `AT_EMPTY_PATH`,
   `renameat2`, `unlinkat`, `mkdirat`, `mknodat`, `symlinkat`.
5. Where a syscall rejects `O_PATH` descriptors (`fgetxattr`, `fchmod`,
   `FS_IOC_GETVERSION`), dcfs reopens the descriptor through its
   `/proc/self/fd/N` magic link, for regular files and directories only.
   For symlinks and special files it uses the path-based `*xattr`,
   `fchmodat` and `utimensat` calls on the same magic link. These are
   derived from a descriptor, not from a stored path.
6. Handles are stored serialized with their device id and are the only
   durable reference to a backing object.
7. The one exemption, permanent (russ, 2026-12-11: "Let's not use
   IGNORE_MTAB, and instead permit that as the one path exemption"):
   libfuse's mtab handling. After mount(2), libfuse's
   `mtab_needs_update` (lib/mount_util.c) lstats `/etc/mtab`;
   where `/etc/mtab` and `/run/mount/utab` exist it also checks both
   with access(2), takes the realpath(3) of the mount point's parent
   (`fuse_mnt_resolve_path`, lib/mount.c) and runs
   `/bin/mount --no-canonicalize -i -f` to record the mount. This is
   libfuse's own record of the mount table, not dcfs's code; russ chose
   to keep it rather than build libfuse with `IGNORE_MTAB`. The guest
   test exempts exactly these calls and nothing broader
   (`test/qemu/guest/path_syscalls.h`, `WithoutLibfuseMtab`).
