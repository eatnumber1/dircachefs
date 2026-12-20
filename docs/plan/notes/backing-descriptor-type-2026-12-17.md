# A type for backing descriptors

Written by: Opus 5.5 (2026-12-17)

Status: design note, no code changed. Row F1556. Every count below was
measured by `git grep` on main `5c78d9f84`; the patterns are given with
each count so it can be measured again. A path that starts with `dcfs/`,
`test/`, `tools/` or `docs/` is this repository at that commit.

russ's rulings this note answers:

- (2026-12-17) chose "A type for backing descriptors", described to him
  as: "Give backing file descriptors their own type that only the
  Backing* functions accept, so the compiler refuses a raw call.
  Strongest, no list to keep, but a large change across dcfs that
  Product would own and that needs a design first."
- (2026-12-17, later) "Since backing descriptors are getting their own
  type, they can become overloads of the existing syscalls:: functions,
  but in a separate header."

Earlier rulings that bound it: no wrapper class for the backing
(`docs/rules/style/no-backing-class.md`), so this is a descriptor type and
free functions, not an object with methods; close stays usable, for clean
shutdown; fsck.dcfs and umount.fuse.dcfs are outside the wrappers' purpose
and use the thin calls.

## 0. The answer in brief

- `BackingFd` (an owned backing descriptor) and `BackingDirFd` (the
  borrowed `*at` argument, with its own `Cwd()`), in `dcfs/backing_fd.h`.
  Neither converts to `int`, `FileDescriptor`, `DirFd` or `BorrowedFd`, and
  neither is made from them, except through one passkey holder,
  `BackingAccess`.
- The fault-injecting, trace-recording wrappers stop being named
  `Backing*`. They are overloads in `dcfs::syscalls` on `BackingFd` and
  `BackingDirFd`, declared in `dcfs/backing_syscalls.h`:
  `syscalls::read(const BackingFd &, ...)` beside the thin
  `syscalls::read(const FileDescriptor &, ...)` of `dcfs/syscalls.h`.
  Overload resolution picks the wrapper; no deleted overloads are needed.
- What the compiler cannot see, and so what stays checked: who calls
  `BackingAccess` (one matcher, a file pattern, no golden), and paths
  (a string is not a descriptor; `fds_never_paths_test` keeps covering
  the daemon after mount).
- Goes: `thin_syscall_twin` and its sites list, `door_twin_call` and
  `twin_list_problems`, the `backing_syscalls_users` golden and its test.
  Stays: `fd_raw_users` and `raw_fd_access` (they guard a different
  property, the int inside a `FileDescriptor`).
- Nine slices of about 800 lines. The type and its compile-fail tests
  first, then the overload layer, then the daemon by area, then the
  tests, and the old checks and names last.

## 1. Inventory

### 1.1 The calls through the `Backing*` functions

Pattern: a call of any of the 48 names in `dcfs/backing_syscalls.h`,
`\bBacking(Read|Readv|Openat|...|Umount2)\(`, outside
`dcfs/backing_syscalls.{h,cc}`. Measured: 2231 lines in 166 files.

| Where | Files | Lines |
|---|---|---|
| shipped `dcfs/` (not `_test`, not `testonly/`) | 12 | 140 |
| `dcfs/*_test*` and `dcfs/testonly/` | 45 | 877 |
| `test/` | 86 | 1108 |
| `bench/`, `third_party/`, `tools/` | 23 | 106 |

Of the 2231, 838 pass `DirFd::Cwd()` (pattern
`Backing[A-Z]\w*\(DirFd::Cwd\(\)`), 24 of them in shipped `dcfs/`: a
call on an absolute path. The path-only forms, over the whole tree:
`BackingSetxattr` 71, `BackingGetxattr` 26, `BackingListxattr` 15,
`BackingRemovexattr` 9, `BackingTruncate` 15, `BackingMount` 122,
`BackingUmount2` 97.

The shipped 140, sorted by whether the descriptor or path is on the
backing filesystem (read by hand, call by call):

| File | Backing | Not backing | What the others are |
|---|---|---|---|
| `dcfs/backing.cc` | 72 | 10 | `ProcDir::Open`, `ProcDir::SharesMyUserNamespace`, `ProcDir::Handle`, `ReadFileBeneath`, `NumericEntries` (`/proc`), `ReadInotifyEvents` (the inotify fd) |
| `dcfs/clone_source.cc` | 6 | 7 | the mount namespace files, `/`, `.`, `/proc/thread-self/fd`, the readlink of the source's `/proc/self/fd` link, the `MS_PRIVATE` mount of `/` |
| `dcfs/device_id.cc` | 4 | 0 | |
| `dcfs/file_handle.cc` | 2 | 0 | |
| `dcfs/main.cc` | 2 | 13 | `ReadProcValue` (`/proc/sys`), the cache file and its directory, `/dev/null`, fusectl, the mount point |
| `dcfs/mounts_below.cc` | 2 | 1 | `BackingStackDepth`'s statx of overlay layer paths |
| `dcfs/umount_helper.cc` | 0 | 10 | the daemon's lock directory and files |
| `dcfs/sqlite_files_at.cc` | 0 | 5 | the cache database's directory |
| `dcfs/cache_fs_regime.cc` | 0 | 2 | the cache database |
| `dcfs/fsck.cc` | 0 | 2 | the cache database |
| `dcfs/startup_channel.cc` | 0 | 1 | `/dev/null` |
| `dcfs/remount.cc` | 0 | 1 | a remount of the dcfs mount |
| total | 88 | 52 | |

So 52 of the 140 shipped `Backing*` calls do not touch the backing
filesystem. They go through `Backing*` because `thin_syscall_twin`
refuses the thin call of any function that has a twin, whatever its
descriptor is. The link-time fault wraps of a `Backing*` symbol therefore
also catch dcfs's own `/proc`, lock-file and database calls; the type ends
that, since a call on a `FileDescriptor` can only reach the thin layer.

The tools are the same: `tools/ci_system_host.cc`,
`tools/commit_subjects.cc`, `tools/gate_child.cc`,
`tools/history_gate_main.cc`, `tools/history_gate_fixture.cc` and
`tools/nfs_stock_trace.cc` call `Backing*` on their own files and pipes
(15 lines; the other 6 are the matcher fixtures).

### 1.2 Where a backing descriptor is made

Shipped code, by symbol:

- The SOURCE: `PrepareDaemon` in `dcfs/main.cc` opens `args.source` by
  path (`BackingOpenat(DirFd::Cwd(), ...)`), the one path open of the
  backing tree in the daemon; `HeldSourceMount` (`dcfs/mounts_below.h`)
  holds it.
- The clone: `CloneSource` (`dcfs/clone_source.cc`) reads the source's
  `/proc/self/fd` link, reopens that path in a private mount namespace,
  `open_tree(OPEN_TREE_CLONE)`s it (a thin call: no twin exists) and opens
  `.` of the clone.
- Mount descriptors: `InitRoot` puts the root into `MountFds`
  (`MountFds::Insert`), which `FileHandle::Open` hands to
  `BackingOpenByHandleAt`.
- Nodes: `OpenNode` (by handle, `FileHandle::Open`), `ReopenFd` (by the
  `/proc/self/fd` magic link), `CreateAt`, `TmpfileAt`, `ProbeChild`,
  `HolderBelowSource`, `OpenRoot`, `FindSubvolumeNow`, `PinBoundary`,
  `VerifyBackingIdentity` (`dcfs/backing.cc`), and `IoctlAllowingOPath`'s
  reopen in `dcfs/device_id.cc`.

### 1.3 Where one is kept

`MountFds::fds_`; `HeldSourceMount::fd_`; `FoundSubvolume::holder`;
`PinnedRoot::fd`; in `DirCacheFS` (`dcfs/dir_cache_fs.h`)
`BackingFile::fd`, `BackingFile::write_fd`, `OpenFile::own_fd`,
`Removed::fd`, `Pin::fd`, the `held` descriptor of a removal
(`HoldForRemoval`); and `WrittenFiles::entries_`.

### 1.4 Where one is passed

Every descriptor parameter of `dcfs/backing.h` but `ReadInotifyEvents`
and `ProcDir`'s (55 `FileDescriptor` lines in the header), the
`absl::optional_ref<const FileDescriptor>` open-descriptor parameters of
the attribute functions, `CloneSource`, `GetDeviceId`,
`GetSubvolumeInfo`, `FileHandle::FromFd`, `FileHandle::FromDirEntry`,
`DirCacheFS::IoFd`, `DirCacheFS::OpenFdOf`, `DirCacheFS::RecordHeldAttrs`,
`DirCacheFS::RecordWrittenAttrs` and `DirCacheFS::RegisterBackingFile`.

`FileDescriptor` lines in shipped `dcfs/` outside the syscall layer and
`fd.*`: 399 in 33 files (`backing.cc` 141, `backing.h` 55,
`dir_cache_fs.cc` 48, `main.cc` 23, `umount_helper.cc` 22,
`dir_cache_fs.h` 22, `clone_source.cc` 13, the rest 9 or fewer). `DirFd`
lines there: 30.

### 1.5 Thin calls on a backing descriptor today

The gap F1556 names. Of the 96 thin `syscalls::` lines in shipped `dcfs/`
(15 files), three act on the backing filesystem and have no twin:

- `syscalls::open_tree` of the source copy in `CloneSource`;
- `syscalls::inotify_add_watch` on `ProcFdPath` of a node in
  `DirCacheFS::Adopt` (the watch of an adopted writable open);
- `syscalls::ioctl_fuse_backing_open` in
  `DirCacheFS::RegisterBackingFile` (on branch `ioctl-template` this moves
  to `RegisterPassthroughBackingFile` in `backing.cc`).

The rest are credentials and capabilities, rlimits, `uname`, `poll`,
`fork`, the syslog socket, `flock` of the instance lock, `/proc` reads,
`realpath`, and the inotify descriptor itself.

### 1.6 Descriptors that are not backing

Shipped `dcfs/` (outside `_test` and `testonly/`), lines by pattern:

| Kind | Where | Lines |
|---|---|---|
| `/dev/fuse` | `fuse_session_fd` in `main.cc` and `dir_cache_fs.cc` | 5 |
| the cache database and its directory | `sqlite_files_at.cc` (`g_held`), `cache_fs_regime.cc`, `main.cc`, `fsck.cc` | 40 for `g_held` and its users |
| `/proc` | `"/proc` literals; `ProcDir::` | 23; 17 |
| `/sys` | `"/sys` literals | 3 |
| fusectl | `kFuseConnections` (`main.cc`, `umount_helper.cc`) | 8 |
| the inotify descriptor | `syscalls::inotify_init1` (`DirCacheFS::adopted_closes_`) | 1 |
| lock files | `InstanceLock::`, `OpenDaemonLockDir` | 4; 4 |
| the syslog socket | `syscalls::socket(` (`SyslogSink`) | 1 |
| socket pairs, `/dev/null` | `socketpair`, `"/dev/null"` | 2; 2 |
| pidfds, signalfds, pipes, `mkstemp` | none in shipped `dcfs/` | 0 |

pidfds (53 lines), `signalfd` (11), pipes (13) and `mkstemp` (13) are all
in tests, `testonly/` and tools.

### 1.7 Names that encode the type

Link-time fault wraps name a function by its mangled symbol, which
encodes its parameter types (`14FileDescriptor`, `5DirFd`). Lines that do:
64, in `dcfs/BUILD.bazel`, `third_party/pynfs/BUILD.bazel`,
`dcfs/testonly/hold_hooks.cc`, `dcfs/clone_source_test.cc`,
`dcfs/umount_helper_test.cc`, `dcfs/backing_subvolume_fault_test.cc` and
`third_party/pynfs/pynfs_runner_cleanup_test.cc`. Every wrapped
`Backing*` and `syscalls::` symbol whose descriptor becomes a
`BackingFd` gets a new mangled name (section 8).

### 1.8 The lists the checks keep

`dcfs/backing_syscalls_users.txt`: 185 targets.
`tools/thin_syscall_twin_sites.txt`: 12 sites. `dcfs/fd_raw_users.txt`:
8 targets.

## 2. The type

```cpp
// dcfs/backing_fd.h
namespace dcfs {

class BackingAccess;

// A descriptor on the backing filesystem. The calls on it are the
// overloads of dcfs/backing_syscalls.h; the thin calls of syscalls.h do
// not take it. Made only by those overloads (and BackingAccess).
class BackingFd {
 public:
  BackingFd() = default;  // invalid
  BackingFd(BackingFd &&) noexcept = default;
  BackingFd &operator=(BackingFd &&) noexcept = default;
  BackingFd(const BackingFd &) = delete;
  BackingFd &operator=(const BackingFd &) = delete;

  bool valid() const { return fd_.valid(); }
  // close(2), for a clean shutdown; the destructor closes too.
  absl::Status Close() { return fd_.Close(); }

 private:
  friend class BackingAccess;
  explicit BackingFd(FileDescriptor fd) : fd_(std::move(fd)) {}
  FileDescriptor fd_;
};

// The `*at` argument on the backing filesystem, as DirFd is for the
// thin calls: a borrowed BackingFd, or AT_FDCWD for an absolute path that
// names a backing object (Cwd()).
class BackingDirFd {
 public:
  BackingDirFd(const BackingFd &fd  // NOLINT(google-explicit-constructor)
                   ABSL_ATTRIBUTE_LIFETIME_BOUND)
      : fd_(&fd) {}
  static BackingDirFd Cwd() { return {}; }
  const BackingFd *absl_nullable descriptor() const { return fd_; }

 private:
  BackingDirFd() = default;
  const BackingFd *absl_nullable fd_ = nullptr;
};

}  // namespace dcfs
```

How it is made. Only the opening overloads of section 3 return one:
`openat(BackingDirFd, ...)`, `open_by_handle_at`, `open_tree` of a
backing descriptor, and the reopen through the magic link. Each makes it
from the thin call's `FileDescriptor` through
`BackingAccess::Wrap(FileDescriptor)`. No constructor takes an `int`, a
`FileDescriptor`, a `DirFd` or a `BorrowedFd`. Shipped code needs no
adoption: the kernel hands dcfs no backing descriptor that dcfs did not
open (the SOURCE is opened by path, section 4.1; libfuse hands in only
`/dev/fuse`). The one adoption is for tests (section 4.4).

How it converts. Never implicitly, and never at all outside
`BackingAccess`: no `operator int`, no `operator*`, no `get()`.
`BackingAccess::Get(const BackingFd &)` gives the inner
`const FileDescriptor &`, and `BackingAccess::Release(BackingFd &&)` the
inner `FileDescriptor`. The int itself is still reached only through
`FdAccess`, inside the thin layer: the overloads pass the inner
`FileDescriptor` to the thin call and never need the number.

How it closes. The inner `FileDescriptor`'s destructor and `Close()`,
which call the thin `syscalls::close`. Close is not hooked today (no
`BackingClose`); it stays unhooked, and a fault in close (EIO from a
writeback) is out of this change's scope.

`BackingDirFd` or `DirFd<Backing>`. A class of its own. Making `DirFd` a
template would change every thin `*at` signature and the mangled name of
every wrapped thin symbol (`syscalls::open_tree` is wrapped by name in
`dcfs/clone_source_test.cc`), for no gain: the two are never mixed in one
call except `linkat` and `renameat2`, whose two directories are both
backing or both not.

`ProcFdPath` gets no `BackingFd` overload: a backing descriptor's
`/proc/self/fd/<n>` path is a string that the thin path calls would
accept. The calls that use that path today become overloads taking the
`BackingFd` (section 3.3), which build the path inside
`dcfs/backing_syscalls.cc`.

## 3. The calls

### 3.1 Overloads, not `Backing*` names

Per russ's second ruling, `dcfs/backing_syscalls.h` declares, in
`dcfs::syscalls`, an overload of each thin function that reaches the
backing filesystem, with `BackingFd` for `const FileDescriptor &` and
`BackingDirFd` for `DirFd`:

```cpp
// dcfs/backing_syscalls.h
namespace dcfs::syscalls {

absl::StatusOr<size_t> read(const BackingFd &fd, void *buf, size_t count);
absl::StatusOr<BackingFd> openat(BackingDirFd dirfd,
                                 std::string_view pathname, int flags = 0,
                                 mode_t mode = 0);
absl::StatusOr<BackingFd> open_by_handle_at(const BackingFd &mount_fd,
                                            const file_handle &handle,
                                            int flags = 0);
absl::Status renameat2(BackingDirFd olddirfd, std::string_view oldpath,
                       BackingDirFd newdirfd, std::string_view newpath,
                       unsigned int flags);
// ... one per thin function in thin_syscall_twin.query's list but mount
// and umount2 (section 4.1), plus section 3.3's.

}  // namespace dcfs::syscalls
```

```cpp
// dcfs/backing_syscalls.cc
absl::StatusOr<size_t> syscalls::read(const BackingFd &fd, void *buf,
                                      size_t count) {
  return syscalls::read(BackingAccess::Get(fd), buf, count);
}
```

The inner call resolves to the thin overload, since its argument is a
`FileDescriptor`; nothing here can recurse.

Overload resolution picks the wrapper. The two overloads take disjoint
types with no conversion between them, so for a `BackingFd` argument only
the backing overload is viable and for a `FileDescriptor` only the thin
one. A deleted overload is not needed.

How the error reads where the overload is not declared. Checked with the
pinned clang 22.1.8 (`-std=c++20 -fsyntax-only`) on a stand-in with the
same shapes (the scratch file is not committed):

```text
error: no viable conversion from 'const BackingFd' to 'const FileDescriptor'
   40 |   return syscalls::read(b, &c, 1) + ...
note: passing argument to parameter 'fd' here
   19 | int read(const FileDescriptor &fd, void *buf, size_t count);
...
error: no matching function for call to 'fcntl'
note: candidate function template not viable: no known conversion from
      'const BackingFd' to 'const FileDescriptor' for 1st argument
```

The message names the type and the thin declaration, not the header to
include. Two ways to make it name the header, both rejected:

- `= delete("...")` with a reason in `dcfs/syscalls.h`: clang 22.1.8
  takes it in C++20 but warns "'= delete' with a message is a C++2c
  extension [-Wc++26-extensions]", an error here
  (`docs/rules/style/warnings-are-errors.md`); and it would put one
  deleted declaration per backing call into the thin header, a list.
- A bare `= delete` per call: the same list, and the message ("attempt to
  use a deleted function") says less than the one above.

Instead `dcfs/backing_fd.h` is a header of the `//dcfs:backing_syscalls`
library, so a target that can name a `BackingFd` has the overloads too;
the error above then means a call that has no backing overload yet,
whose fix is to add one. The class comment of `BackingFd` names
`dcfs/backing_syscalls.h`.

### 3.2 The rule texts

This supersedes the 2026-12-16 `Backing` prefix for the syscall-shaped
wrappers (`docs/rules/style/flat-namespaces.md`). That ruling's reason
was that without the `syscalls::` qualifier a generic name (`Write`,
`Mount`) binds silently to a same-named member or helper; the overloads
keep the qualifier, which the same rule requires on every call
(`syscalls::open(...)`), so the reason no longer applies. `backing.h`'s
own names (`Startup`, `ResolveName`, `BackingNlink`, `BackingStackDepth`,
`BackingCall`) stay.

Checked against the matchers:

- `tools/style_matchers/nested_dcfs_namespace.query` allows
  `::dcfs::syscalls` by name, in any file: the overloads need no change
  there.
- `tools/style_matchers/function_names.query` allows lower-case names in
  `dcfs::syscalls` only in `dcfs/syscalls(_process|_flock)?.{h,cc}`. Its
  file pattern gains `dcfs/backing_syscalls.{h,cc}` (one edit, slice 2).
- `docs/rules/style/syscall-wrappers.md` says nothing but wrappers live in
  `dcfs::syscalls` "so no ADL hook can be found through it". Still true:
  `BackingFd` is in `dcfs`, not `dcfs::syscalls`, so an unqualified call
  with a `BackingFd` argument does not look in `dcfs::syscalls`.

The sentence for `docs/rules/style/syscall-wrappers.md` (slice 2), in
place of the `Backing*` twin text: "A wrapper whose descriptor or
directory argument is on the backing filesystem has an overload of the
same name in `dcfs/backing_syscalls.h` taking `BackingFd` or
`BackingDirFd` (`dcfs/backing_fd.h`); the thin functions of `syscalls.h`
do not accept those types, so a backing call reaches the overload, and
the overloads are where fault injection and tracing hook: the overloads
are thin too, one call each, and the hooks are link-time wraps of their
symbols."

### 3.3 Overloads that do not exist today

From section 1.5 and the magic-link calls of `backing.cc`:

- `open_tree(const BackingFd &, std::string_view, unsigned)` returning
  `BackingFd`: the clone.
- `inotify_add_watch` taking the inotify `FileDescriptor`, a
  `BackingFd` and the mask: watches the backing object through its magic
  link.
- The by-link forms, taking an O_PATH `BackingFd` and building
  `/proc/self/fd/<n>` inside: `getxattr`, `listxattr`, `setxattr`,
  `removexattr`, `truncate`, and `open(const BackingFd &, int flags)` for
  `ReopenFd`. `fchmodat` and `utimensat` with `BackingDirFd::Cwd()` and
  `ProcFdPath(fd)` (`FchmodOPath`, `FutimensOPath`) become
  `fchmodat(const BackingFd &, mode_t)` and
  `utimensat(const BackingFd &, const timespec[2])` of the same kind.
  Each overload's comment says it acts through the magic link, since the
  name is the path call's.
- `readlink(const BackingFd &)`: `CloneSource`'s read of the source's
  link (a procfs read, kept with the type so the path never leaves the
  overload layer).

`dup` of a backing descriptor has no caller and gets no overload.

### 3.4 fcntl and ioctl

`fcntl` (on main) gets a `BackingFd` overload of the same template form;
checked with the stand-in above, the call `syscalls::fcntl<1>(backing)`
resolves to it when declared and fails as shown when not:

```cpp
template <int kCommand>
  requires(kCommand == F_GETFD || kCommand == F_GETFL)
absl::StatusOr<int> fcntl(const BackingFd &fd);
template <int kCommand>
  requires(kCommand == F_SETFL)
absl::Status fcntl(const BackingFd &fd, int flags);
```

`ioctl` (branch `ioctl-template`, commit `760d4f392`): `BackingIoctl`'s
two typed templates become

```cpp
template <uint64_t kRequest>
  requires IoctlWithArgument<kRequest>
absl::StatusOr<IoctlResult<kRequest>> ioctl(
    const BackingFd &fd,
    typename IoctlRequest<kRequest>::Argument argument);
template <uint64_t kRequest>
  requires IoctlWithoutArgument<kRequest>
absl::StatusOr<IoctlResult<kRequest>> ioctl(const BackingFd &fd);
```

and the untyped one (the forwarded `FUSE_IOCTL` of `IoctlFd` and
`FilesystemIoctlFd`) a `BackingFd` overload of the untyped form. A
request whose `Result` is a descriptor (`NS_GET_PARENT`) is not made on a
backing descriptor; if one ever is, its `Result` for the backing
overload is `BackingFd`.

`FUSE_DEV_IOC_BACKING_OPEN` is made on `/dev/fuse` (a `FileDescriptor`)
with a backing descriptor as its argument: a backing overload whose first
descriptor is not backing,

```cpp
// The FUSE passthrough registration of `backing` on `device`.
absl::StatusOr<int> ioctl_fuse_backing_open(const FileDescriptor &device,
                                            const BackingFd &backing);
```

in `dcfs/backing_syscalls.h`, implemented with the thin request on
`BackingAccess::Get(backing)`. It is resolved by its second argument. It
brings the registration into the hooks, which it is not today (section
1.5). On the `ioctl-template` branch's form, the thin
`IoctlRequest<FUSE_DEV_IOC_BACKING_OPEN>::Argument` stays
`const FileDescriptor &`; a `BackingFd` passed to the thin template fails
to compile.

## 4. Open questions

### 4.1 Paths

The `*at` calls take a `BackingDirFd` and a name. A path with no
descriptor is the case the type cannot reach: a string is not typed.
Recommendation: no `BackingPath` type. `BackingDirFd::Cwd()` is the
typed path: `syscalls::openat(BackingDirFd::Cwd(), args.source, ...)`
returns a `BackingFd`, as `DirFd::Cwd()` does a `FileDescriptor`, and it
needs no further overloads. Shipped uses: two, the SOURCE open in
`PrepareDaemon` and `CloneSource`'s reopen in its namespace. A backing
path passed to a thin call through `DirFd::Cwd()` compiles, as it does
today; after mount `fds_never_paths_test` refuses a syscall of the daemon
that resolves a path from the current directory or from `/`
(`docs/rules/design/fds-never-paths.md`), and before it the startup code
is short and read.

The mount-time calls are not backing: `mount` and `umount2` change the
mount table, not the backing tree. `RemountDcfs` remounts the dcfs mount,
`CloneSource` makes `/` private in its own namespace, and the other 217
call lines are in tests and tools. Recommendation: `BackingMount` and
`BackingUmount2` go, their callers use the thin `syscalls::mount` and
`syscalls::umount2`, and no backing overload exists. The SOURCE open is
the only path-to-backing step at startup, and it is typed as above.

### 4.2 Descriptors dcfs passes to the kernel

`FUSE_DEV_IOC_BACKING_OPEN`: section 3.4, an overload in
`dcfs/backing_syscalls.h`. After it the kernel does passthrough I/O on
the backing file itself, which no hook of dcfs sees, today or after.

### 4.3 fork and exec

No backing descriptor crosses an exec: the opening overloads add
`O_CLOEXEC` (`BackingOpenat` and `BackingOpenByHandleAt` do today), and
the shipped `dup2` calls (`RunProgram` in `dcfs/subprocess.cc`,
`startup_channel.cc`, `main.cc`) copy only pipes and `/dev/null`. A
fork copies the address space, so a `BackingFd` is still a `BackingFd` in
the child (the daemon's `ForkSplit`). Recommendation: nothing to do;
the opening overloads' `O_CLOEXEC` keeps it so, and a test of one of
them checks `FD_CLOEXEC` on the result through
`syscalls::fcntl<F_GETFD>` (the backing overload).

### 4.4 Tests and testonly

Tests reach backing objects three ways: by absolute path (838 lines with
`DirFd::Cwd()`), through dcfs's own functions (114 calls of `InitRoot`,
`OpenNode`, `Startup`, `ReopenFd`, `CreateAt`, `TmpfileAt`, `StatFd`,
`ReadFile`, `CloneSource`, `GetDeviceId`, `GetSubvolumeInfo` and
`FileHandle::FromFd`), and with descriptors other calls made (a btrfs
subvolume fixture, an open through the dcfs mount).

Recommendation:

- By path: `syscalls::x(BackingDirFd::Cwd(), path, ...)`, a mechanical
  rewrite of `BackingX(DirFd::Cwd(), ...)`. It keeps every test's calls on
  the hooked layer, as now, so no fault test's counts change.
- Tests of the kernel alone (`kernel_facts_*`), tools and `bench/` use
  the thin calls on `FileDescriptor`: nothing of dcfs is under test there.
- A descriptor from elsewhere: `AdoptBacking(FileDescriptor) -> BackingFd`
  in a `testonly = True` library, `//dcfs/testonly:backing_adopt`. Bazel
  refuses a shipped target that depends on a testonly one, so no list
  confines it. It is one of the two `BackingAccess` holders outside the
  overload layer (section 4.6).

### 4.5 The trace recorder and fault injection

What exists: link-time `--wrap` of mangled `Backing*` and `syscalls::`
symbols (`dcfs/testonly/hold_hooks.cc` and the six other files of section
1.7), libc-level `--wrap` (`wrapper_calls`), and the `ProtocolEvents`
observer, called by hand before each backing syscall in `backing.cc`
(`BackingCall`, 56 sites). The trace recorder writes its own file with
`BackingWrite`, a non-backing call that becomes the thin `write`.

Recommendation: the overloads stay plain forwards, so the hooks stay
link-time wraps of their symbols; each slice that moves a wrapped call to
an overload renames its wrap (section 8). The type does not place
`BackingCall`: the overloads hold no `Context`. What it adds is that every
backing syscall now passes through a wrappable symbol, the three of
section 1.5 included, and that no non-backing call does.

### 4.6 Who makes and unwraps the type

The whole enforcement is who may call `BackingAccess`:

- `Wrap(FileDescriptor) -> BackingFd`: the opening overloads in
  `dcfs/backing_syscalls.cc`, and `AdoptBacking` in `dcfs/testonly/`.
- `Get(const BackingFd &) -> const FileDescriptor &`: every overload in
  `dcfs/backing_syscalls.{h,cc}` (the templates of `fcntl` and `ioctl` in
  the header included); `ioctl_fuse_backing_open` is one of them.
- `Release(BackingFd &&) -> FileDescriptor`: nobody today. Close is
  `BackingFd::Close()`.

How that is confined. A friend list cannot do it: C++ cannot befriend
"the functions of one file", and befriending each overload is a list of
some 55 declarations in `dcfs/backing_fd.h`. Bazel visibility cannot
either: its unit is a package, and without `layering_check` (enabled only
for `//tools/warnings:umbrella_fixture`) a header reachable transitively
can be included without a direct dependency. Recommendation: one
matcher, `tools/style_matchers/backing_access.query`, that reports a call
of a `BackingAccess` member outside `dcfs/backing_syscalls.{h,cc}`,
`dcfs/backing_fd.h` and `dcfs/testonly/backing_adopt.{h,cc}`, as
`raw_fd_access.query` does for `FdAccess` with its file pattern; it has a
good and a bad fixture, and no allowlist. If `layering_check` is turned
on for `//dcfs/...` later, moving `backing_syscalls` and `BackingAccess`
into a package of their own with private visibility replaces the
matcher.

## 5. What becomes redundant

With every backing descriptor a `BackingFd` and the overloads in place:

- `thin_syscall_twin` (`tools/style_matchers/thin_syscall_twin.query`,
  docs/style.md 1.6b) and `tools/thin_syscall_twin_sites.txt`: a thin call
  on a backing descriptor does not compile, and the thin names no longer
  have a differently named twin to point to. Its purpose (trace and fault
  completeness, step 25.57, `8a4a5c940`) is kept by the type, the F1556 gap
  (functions without a twin) included.
- `door_twin_call` and `twin_list_problems` (`tools/style_checks.py`):
  they derive `thin_syscall_twin`'s name list from the `Backing*` bodies,
  and go with it.
- `dcfs/backing_syscalls_users.txt`, `//dcfs:backing_syscalls_users`,
  `//tools:backing_syscalls_users_test` and
  `tools/backing_syscalls_users.py`: depending on `//dcfs:backing_syscalls`
  gives nothing but calls on a `BackingFd`, and a target can only have one
  from those calls, dcfs's own functions or the testonly adoption. Which
  targets reach the backing filesystem is then what the type says, not a
  list.

What remains:

- `fd_raw_users.txt` and `raw_fd_access.query`: they keep the int inside a
  `FileDescriptor` to the syscall layer, a different property (ownership,
  docs/style.md 1.2). `backing_syscalls` does not need to join
  `fd_raw_users`: the overloads pass the inner `FileDescriptor`.
- `fds_never_paths_test`: paths (section 4.1).
- The new `backing_access.query` (section 4.6).
- `flock_users_test`, `banned_symbols.txt`: untouched.

The rule texts that change in the last slice: docs/style.md 1.6b and 1.8,
`docs/rules/style/syscall-wrappers.md`,
`docs/rules/style/flat-namespaces.md`,
`docs/rules/style/backing-syscalls-only-in-backing.md` (its golden and
twin sentences), and the comments of `//dcfs:syscalls`,
`//dcfs:backing_syscalls` and `//dcfs:fd_raw` in `dcfs/BUILD.bazel`.

## 6. A model?

No model change. The rule "model everything that is stateful or
concurrent" (`docs/rules/process/formal-model-everything.md`) and "the
contracts dcfs keeps go in the model" cover protocol states and the
contracts dcfs keeps with the kernel and its callers. This is neither:
"every backing syscall is made through a hooked symbol" is a property of
the program text, the same in every state and interleaving, and the type
checker proves it for all executions at once. What it changes for the
models is the observation: the trace recorder and the fault sweep, which
feed `formal/`'s trace validation, now see every backing call and no
other. No action, state or property of `formal/dcfs.tla`,
`formal/reval.tla`, `formal/lifetime.tla` or `formal/subvol_pins.tla` is
added or changed, so `tools/repo_shape_models.txt` is untouched.

## 7. The slices

Each builds and passes on its own; the old `Backing*` functions live
beside the overloads until the last slice, and `thin_syscall_twin` keeps
covering the code not yet converted.

1. **The type** (about 350 lines). `dcfs/backing_fd.{h,cc}`,
   `BackingAccess`, `dcfs/backing_fd_test.cc`, and
   `backing_access.query` with its fixtures. Compile-fail tests, as
   `dcfs/fd_test.cc` does for `FileDescriptor`:
   `static_assert(!std::is_constructible_v<BackingFd, int>)`, the same for
   `FileDescriptor` and `BorrowedFd`;
   `!std::is_convertible_v<BackingFd, X>` and `<const BackingFd &, X>` for
   `X` each of `int`, `const FileDescriptor &`, `DirFd`, `BorrowedFd`;
   `!std::is_copy_constructible_v<BackingFd>`; `BackingDirFd` not made
   from a `FileDescriptor` or a `DirFd`. A concept over the thin layer in
   a translation unit that includes only `syscalls.h` and `backing_fd.h`,
   `requires(const BackingFd &fd, void *b) { syscalls::read(fd, b, 1); }`
   false, and the same for `fcntl<F_GETFL>`, `openat` with a
   `BackingDirFd`, and `ioctl`. (Checked with the stand-in: the concept is
   false without the overload and true with it.)
2. **The overloads** (about 800). Every `Backing*` function gets its
   `dcfs::syscalls` overload on the new types (the old ones forward to
   nothing new; both exist), plus the fcntl and ioctl forms; the
   overloads call the thin functions, and a hook wraps the overload's own
   symbol (`--wrap` cannot see a call inside the same object).
   `function_names.query`'s file pattern gains
   `dcfs/backing_syscalls.{h,cc}`; `thin_syscall_twin.query` exempts
   `dcfs/backing_syscalls.{h,cc}` whatever the namespace (today it exempts
   only functions of a named namespace other than `dcfs::syscalls`, so the
   overloads' own thin calls would be findings). The rule text of section
   3.2. Tests: `dcfs/backing_syscalls_test.cc` gains the positive concept
   (each overload is viable for a `BackingFd`), one call of each overload
   on a real object whose result is checked (so a wrong callee or swapped
   arguments fail), the success path of the descriptor-making overloads
   with `FD_CLOEXEC` (4.3), and a hooks test that wraps an overload's own
   symbol from another object.
   **Slice 2b, the new backing calls** (about 500; moved out of slice 2 on
   2026-12-17, which was full). Section 3.3's overloads that have no
   `Backing*` twin today (`open_tree` of a backing descriptor,
   `inotify_add_watch` on a `BackingFd`, the by-link xattr, `truncate` and
   `open` forms, `fchmodat` and `utimensat` on a `BackingFd`, `readlink`)
   and the passthrough registration, `FUSE_DEV_IOC_BACKING_OPEN` of a
   `BackingFd`. Each is a new hook, so each gets a test that calls
   it on a real object and one whose wrap is hit. Slices 3 and 5 need it
   first.
3. **The root and the handle layer** (about 800). `FileHandle`,
   `MountFds`, `GetDeviceId`, `GetSubvolumeInfo`, `HeldSourceMount`,
   `CloneSource` and the SOURCE open in `PrepareDaemon` take and make
   `BackingFd`; `backing.h`'s `InitRoot`, `Startup` and `OpenNode`
   follow, with their tests' 114 calls. The wraps of `BackingOpenByHandleAt`,
   `BackingOpenat`, `BackingFstat`, `BackingFstatvfs`, `BackingReadlinkat`,
   `BackingStatx`, `GetSubvolumeInfo`, `FileHandle::FromFd` and
   `syscalls::open_tree` move to the new symbols here.
   Test first: `open_tree` of the clone now goes through the overload;
   `clone_source_test`'s wrap of it is renamed in the same slice and must
   still be hit.
4. **backing.cc** (about 800). The rest of `backing.h` and `backing.cc`:
   every helper of section 1.4, `FoundSubvolume`, `PinnedRoot`, the
   magic-link forms. `ProcDir`, `ReadFileBeneath`, `NumericEntries` and
   `ReadInotifyEvents` keep `FileDescriptor` and move to thin calls;
   `backing.cc` is then exempt from `thin_syscall_twin` by file.
   `hold_hooks.cc`'s `renameat2` wrap moves.
5. **DirCacheFS** (about 600). `dir_cache_fs.{h,cc}`,
   `written_files.{h,cc}`, the inotify watch and the passthrough
   registration through their overloads. Test first: a fault test that
   fails `inotify_add_watch` of an adopted node and one that fails
   `FUSE_DEV_IOC_BACKING_OPEN` through the overload's wrap; both fail
   before this slice, because no wrap of a backing symbol sees those
   calls.
6. **The non-backing shipped calls** (about 400). Section 1.1's 52 lines
   (`umount_helper`, `fsck`, `sqlite_files_at`, `cache_fs_regime`,
   `startup_channel`, `remount`, the rest of `main.cc`, `clone_source`'s
   namespace files), the tools, `bench/` and the trace recorder go to the
   thin calls; `BackingMount` and `BackingUmount2` callers to
   `syscalls::mount` and `umount2`. Test first where a wrap moves off a
   call: `umount_helper_test` wraps `BackingFstatat`, `BackingFstat` and
   `BackingRenameat2` on lock files, which become thin `fstatat`, `fstat`
   and `renameat2` wraps. Then shipped code calls no `Backing*` name, and
   `thin_syscall_twin`, its sites list, `door_twin_call` and
   `twin_list_problems` are deleted.
7. **Tests, dcfs/** (about 900, mechanical). The 877 lines of
   `dcfs/*_test*` and `dcfs/testonly/` to
   `syscalls::x(BackingDirFd::Cwd(), ...)` or a `BackingFd` from dcfs or
   `AdoptBacking`.
8. **Tests, test/** (two slices of about 600 each, mechanical). The 1108
   lines; `kernel_facts_*` to the thin calls.
9. **Delete the names and the golden** (about 500, mostly deletion). The
   `Backing*` functions, `backing_syscalls_users` and its test, the rule
   texts of section 5, and `docs/style.md` 1.6b and 1.8.

Done early (2026-12-20, branch `process-local-calls`): slice 6's
"`clone_source`'s namespace files". `CloneSource`'s calls on the process's
own mount namespace and `/proc` (the opens of `/proc/thread-self/ns/mnt`,
`/`, `.` and `/proc/thread-self/fd`, the `readlinkat` of the fd link, the
`MS_REC | MS_PRIVATE` mount of `/`, and the setns, chroot and fchdir back)
are thin calls in `dcfs/clone_namespace.{h,cc}` (`InPrivateMountNamespace`),
which `dcfs/clone_source.cc` calls with a body that holds the six calls that
reach SOURCE and its clone as `Backing*`. Only the number of a descriptor
crosses into the new file, as the name `body` gives to `read_link`.
`thin_syscall_twin.query` exempts `dcfs/clone_namespace.cc` by file; that
exemption is deleted when slice 3 types `CloneSource` (the file then has no
twin to be exempt from, and the exemption is for the check's name test, not
for the type). The red test was
`CloneSourceTest.TheBackingSeesOnlySourceAndItsClone`; `clone_source_test`'s
wraps of `BackingOpenat`, `BackingReadlinkat` and
`BackingMount` became wraps of the thin `openat`, `readlinkat` and `mount`
(the Backing ones of `BackingOpenat` and `BackingMount` now only record), and
each is still hit by its fault-table rows. Slice 3 still has `CloneSource`'s
parameter and result, `main.cc`'s SOURCE open and `HeldSourceMount`.

Not backing, found by a sweep of shipped `Backing*` calls on 2026-12-20, in
addition to section 1.1's table (each is slice 6's): `dcfs/fusectl.cc`
(`BackingFstatat` of a connection's number in the daemon's own fusectl
mount, new since this note was written), `dcfs/main.cc` (the cache files,
`/dev/null`, the mountpoint), `dcfs/testonly/checking_observers.cc`
(`/dev/console`), `bench/process.cc` (`/proc/sys/vm/drop_caches`) and
`bench/dm_delay.cc` (`/dev/mapper`); `dcfs/device_id.cc` reaches the
backing (a reopen through its `/proc` link) and stays.

Also not backing, for slice 6's tests and tools group, as of the F1638
range: `test/qemu/uml_guest.cc` (`//test/qemu:uml_guest`) calls
`BackingOpenat` and `BackingRead` on `/dev/urandom` and `BackingUmount2`
on the guest's own `/proc`. They are `Backing*` only because
`thin_syscall_twin` forbids the thin calls (its golden's comment says
so); they become thin `syscalls::` calls on a plain `FileDescriptor`,
with the rest of that group.

A slice that only changes types changes no behaviour, and its proof is
that it compiles: the slice-1 assertions keep a raw call from
compiling. Slices 3, 5 and 6 move calls into or out of the hooks, which
the fault tests can see, so each names its failing-first test above.

## 8. Cost and risk

Call sites that change: about 2231 `Backing*` call lines (all of them:
the names go), 399 `FileDescriptor` and 30 `DirFd` lines in shipped
`dcfs/`, the tests' descriptor variables (488 `FileDescriptor` lines in
`dcfs/` tests and `testonly/`, 725 in `test/`, not all backing), and 64
mangled-name lines. Most is mechanical; the judgement is in sections 1.1
and 4.4, call by call, whether a descriptor is backing.

What resists the type:

- **Mangled-name wraps.** While the old and new functions both exist, a
  wrap of the old symbol links and intercepts nothing once dcfs's call
  has moved. A test that counts its fake's hits fails loudly; one that
  only injects a failure could pass without injecting it. Each slice
  renames the wraps of the calls it moves and checks that each moved
  fake is still hit (its test asserts the injected error reaches the
  caller). After slice 9 a stale wrap fails to link (`__real_` of a symbol
  that no longer exists).
- **Paths.** Section 4.1: a backing path in a string is outside the
  type. After mount `fds_never_paths_test` covers the daemon.
- **Test setup that is caught by a fault wrap.** Tests call the hooked
  layer for their own setup today; slices 7 and 8 keep them there, so a
  test that relies on that keeps its counts. Moving setup to thin calls
  is a later, separate choice.
- **`BackingAccess`.** One matcher remains, not zero. A friend list or a
  package boundary would make it zero at the cost of a 55-entry list or
  `layering_check` for all of `dcfs/` (section 4.6).
- **The ioctl branch.** Slice 2's ioctl and passthrough overloads assume
  `ioctl-template` has landed; if it has not, they are written on the
  untyped `BackingIoctl` form and the passthrough wrapper of section 3.4
  takes main's `ioctl_fuse_backing_open` shape.
