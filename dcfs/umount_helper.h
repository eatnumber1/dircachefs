// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_UMOUNT_HELPER_H_
#define DCFS_UMOUNT_HELPER_H_

// umount.fuse.dcfs and umount.fuse (step 15.6b; docs/design.md, "Unmount"):
// the unmount of a dcfs mount, which runs `umount -i` and then, if that ended
// the mount's superblock, waits with no timeout for a shared flock of the lock
// file its daemon put at the mount's device number's name before the unmount
// (russ, 2026-12-12: "Change the main path to the simpler flock version"). A
// daemon holds that flock from the moment its lock file is at the name until
// the kernel tears it down, so the helper's return means the daemon runs no
// more code; after an orderly exit its instance lock is free too, since the
// daemon lets go of it in its own code first. Silent on success, as umount(8)
// is; -v says, at INFO, what it does and waits for.

#include <sys/types.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "absl/base/log_severity.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/mount_dcfs.h"

namespace dcfs {

// The daemon's lock file under its device's name, for RemoveDaemonFiles: its
// name in the lock directory, which is held by its descriptor
// (OpenDaemonLockDir), as is everything the daemon reaches after its mount
// (docs/rules/design/fds-never-paths.md).
struct DaemonLock {
  std::string device;  // the mount's, "major:minor"
  FileDescriptor dir;
  std::string lock_name;
};

// The daemon's side. `mountpoint` as /proc/self/mountinfo will name it
// (symbolic links resolved), to be taken BEFORE the FUSE mount exists:
// afterwards the daemon, which is the one that would answer, cannot look at it.
absl::StatusOr<std::string> CanonicalMountpoint(std::string_view mountpoint);

// The daemon's side, at shutdown. dcfs never unmounts itself (russ,
// 2026-12-11: "Yes, on a signal just leave a dead mount."): if its mount, on
// `device`, is still the topmost at `mountpoint` in `mountinfo`, says that
// it is left for umount, at `severity` (INFO when a signal stopped it, ERROR
// when it never served).
// Says nothing if the mount is gone or detached (an unmount from outside
// ended the loop). Returns whether it said so: the mount is left.
bool SayMountLeft(std::string_view mountinfo, std::string_view mountpoint,
                  std::string_view device, absl::LogSeverity severity);

// The daemon's side, at startup, before its mount: the lock directory `dir`
// (made, the one level, if it is not there: /run is the system's), opened
// O_PATH, for PrepareDaemonFiles, PublishDaemonFiles and RemoveDaemonFiles to
// reach by descriptor.
absl::StatusOr<FileDescriptor> OpenDaemonLockDir(
    std::string_view dir = kDaemonLockDir);

// The daemon's side, after its mount: the mount table of its mount namespace
// (proc_pid_mountinfo(5)), read through `proc`, procfs's root held from
// startup.
absl::StatusOr<std::string> ReadMountinfoAt(const FileDescriptor &proc);

// The daemon's lock file before its mount (PrepareDaemonFiles), locked, under
// a name of its own in the lock directory `dir`: pending-TOKEN.lock, TOKEN 128
// random bits, so that a start never touches a file it did not make. Removed
// if it is still there when this goes (a failed start leaves none);
// PublishDaemonFiles takes it, and `dir`, from it. A start killed before it
// published it leaves it until /run is emptied at boot: nothing reads a
// pending name.
struct PendingDaemonFiles {
  PendingDaemonFiles() = default;
  PendingDaemonFiles(PendingDaemonFiles &&) = default;
  PendingDaemonFiles &operator=(PendingDaemonFiles &&) = delete;
  PendingDaemonFiles(const PendingDaemonFiles &) = delete;
  PendingDaemonFiles &operator=(const PendingDaemonFiles &) = delete;
  // Removes the pending name if it is left (not once published), while
  // `lock` is still held; a failure is logged at WARNING.
  ~PendingDaemonFiles();

  FileDescriptor dir;   // the lock directory; invalid once taken
  FileDescriptor lock;  // the lock file, locked LOCK_EX
  // Set once this process has made the file.
  std::string lock_name;
};

// The daemon's side, after its instance lock and BEFORE its mount (russ,
// 2026-12-11, "Option 1": what can fail is done before the mount): in the
// lock directory `dir`, pending-TOKEN.lock, empty, made with O_EXCL and
// locked LOCK_EX|LOCK_NB. A name that is there is never removed; on a failure
// what was made is removed. Every call is relative to `dir` (docs/design.md,
// "Unmount").
absl::StatusOr<PendingDaemonFiles> PrepareDaemonFiles(FileDescriptor dir);

// The mount a start has made and nobody has attached yet. While `mount` is
// open the kernel gives `device` to no other mount
// (kernel_facts_detached_mount_test, TheDeviceNumberIsKeptUntilTheLastClose).
struct DetachedMount {
  FileDescriptor mount;
  std::string device;  // "0:<minor>", as mountinfo shows it
};

// The daemon's side, after its mount is made and before it is attached: gives
// the lock file of `pending` the name of its device by a rename, over a file
// there only once it has that file's lock. `mount` stays open until this
// returns, so the name is no other start's. On a failure its pending name is
// removed and the device's name left, another daemon's. Invariant: once its
// lock file is at <dev>.lock the daemon holds its flock until the kernel
// tears it down; no code releases it (WaitWhileMakerRuns rests on it).
// docs/design.md, "Which lock key"; formal/instance.tla, LockHeldWhileNamed
// and MakerStopped, and the known bug instance_sends_early.
absl::StatusOr<DaemonLock> PublishDaemonFiles(PendingDaemonFiles pending,
                                              const DetachedMount &mount);

// What the daemon does when its mount is gone and it has shut down, before it
// closes its cache database and lets go of the instance lock (dcfs/main.cc
// does both last, in its own code): removes the lock file at its device's
// name, with unlinkat(2) on the directory's descriptor, so that nothing of it
// is left in the lock directory. Its descriptor stays open, and its flock
// held, until the process exits. A failure is logged at WARNING: the daemon
// goes on shutting down. Where the unlink fails the file stays, as a killed
// daemon's does: the next daemon of the device number takes its lock once
// this one has exited, and replaces it.
void RemoveDaemonFiles(const DaemonLock &lock);

// The helper's side: the lock file of the mount on `device` in `dir`, opened
// read-only before the unmount, for WaitWhileMakerRuns. nullopt, not waited
// on: no lock file (INFO: its daemon has shut down, or is still starting);
// one that cannot be opened (WARNING).
std::optional<FileDescriptor> LockFileToWaitFor(
    std::string_view device, std::string_view dir = kDaemonLockDir);

// The helper's side, after the unmount: waits, with no timeout, for a shared
// flock of `lock_file` (the lock file of `target`'s daemon), then lets go of
// it. The return means the maker runs no more code (PublishDaemonFiles);
// after its orderly exit, that its instance lock is free too; after a kill,
// not always (docs/design.md, "Unmount", a stated limit). An error if the
// flock fails (a signal).
absl::Status WaitWhileMakerRuns(std::string_view target,
                                const FileDescriptor &lock_file);

// Whether `path` names the file `fd` is open on now: false if there is no such
// name (ENOENT) or it names another file (a different device or inode number).
// Any other failure of a lookup (a path through a file, a denied search) is an
// error that names the path.
absl::StatusOr<bool> PathStillNames(const FileDescriptor &fd,
                                    std::string_view path);

// The helper: runs `umount -i` for `args.target` with the options given and,
// if the target is a dcfs mount, the unmount was not lazy or in another mount
// namespace, and it ended the superblock (fusectl says so), waits until the
// daemon whose lock file was at its device's name runs no more code
// (WaitWhileMakerRuns). A lazy unmount detaches the mount at once, as
// umount -l promises; the daemon exits when the last user lets go.
//
// Returns umount(8)'s exit status in the payload when it failed
// (ExitStatusFor), with no message: umount printed it; one that could not be
// started has a message ("running /bin/umount").
absl::Status UmountAndWait(const UmountArgs &args);

}  // namespace dcfs

#endif  // DCFS_UMOUNT_HELPER_H_
