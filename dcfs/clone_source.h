// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The clone of SOURCE's mount that dcfs reads and writes the backing tree
// through (docs/plan/notes/clone-of-source-plan-2026-12-15.md, slice S4a).
#ifndef DCFS_CLONE_SOURCE_H_
#define DCFS_CLONE_SOURCE_H_

#include <string>

#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/mount_fds.h"
#include "dcfs/mounts_below.h"

namespace dcfs {

// A directory descriptor of the root of a private, non-recursive clone of
// the mount `source` is on, rooted at `source`: no mount below SOURCE is in
// it, so a directory a mount covers is served as itself. The caller enters a
// new mount namespace whose mounts are private, clones there, and returns to
// its own namespace, root and working directory, or fails: no mount made
// outside reaches the clone (formal/ident.tla, NoMountServed), and the
// kernel refuses requests that remove a name the host mounts on
// (HostMountsKept). SOURCE is found again in the new namespace from the path
// of `source`, and must be the same directory.
absl::StatusOr<FileDescriptor> CloneSource(const FileDescriptor &source);

// Another such clone, which moves no access time (MOUNT_ATTR_NOATIME, on this
// mount alone), for what dcfs reads for itself: a readlinkat has no flag for
// that.
absl::StatusOr<FileDescriptor> CloneSourceNoAtime(const FileDescriptor &source);

// The two, and how SOURCE's own mount maps ids (statmount(2), which every
// kernel that dcfs runs on has: a failure is an error), as a start makes
// them (PrepareDaemon in main.cc, and each test that
// starts dcfs over a SOURCE in its own process).
struct SourceClones {
  FileDescriptor serving;
  FileDescriptor no_atime;
  SourceIdMap id_map;
};
absl::StatusOr<SourceClones> CloneSourceToServe(const FileDescriptor &source);

// The /proc/self/mountstats of a mount namespace that has nothing but a clone
// of SOURCE's mount below the root of who opened it, open: read again from its
// start, it tells of SOURCE's file system as it is then. The mounts of the
// machine are not in it, so it keeps none of them busy, and none that is made
// at SOURCE's path later is taken for SOURCE's. SOURCE's clones above are in no
// namespace, and so in no such file.
// Pinned: NfsFactsTest.TheSillyRenameCountInANamespaceThatHoldsTheCloneAlone
absl::StatusOr<FileDescriptor> OpenMountStats(const FileDescriptor &source);
// Its text now. For a daemon, which has the mount held apart, and before it
// mounts over it: the clone that it serves has no path to be found by.
absl::StatusOr<std::string> ReadMountStats(const HeldSourceMount &source);

}  // namespace dcfs

#endif  // DCFS_CLONE_SOURCE_H_
