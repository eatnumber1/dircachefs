// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What DirCacheFS serves where another file system or subvolume begins: stubs,
// placeholders and automount points.

#include <asm-generic/errno.h>
#include <endian.h>
#include <fcntl.h>
#include <linux/btrfs.h>
#include <linux/fs.h>
#include <linux/fuse.h>

// include-cleaner looks for WIFEXITED in <stdlib.h>, not <cstdlib>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the macro's header
#include <stdlib.h>
#include <sys/ioctl.h>  // IWYU pragma: keep (FS_IOC_* macros)
#include <sys/stat.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/base/log_severity.h"
#include "absl/cleanup/cleanup.h"
#include "absl/container/btree_map.h"
#include "absl/container/btree_set.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/log/check.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/proc_status.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/mount_fds.h"
#include "dcfs/mountpoints.h"
#include "dcfs/protocol_events.h"
#include "dcfs/subvolume.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/testonly/connection_watch.h"
#include "dcfs/testonly/dir_cache_fs_test_fixture.h"
#include "dcfs/testonly/fs_faults.h"
#include "dcfs/testonly/list_and_probe.h"
#include "dcfs/testonly/observers.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::absl_testing::StatusIs;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Key;
using ::testing::Not;
using ::testing::Optional;
using ::testing::UnorderedElementsAre;

// A request on a name mountpoints= names, with nothing mounted over it,
// reaches DirCacheFS::ServeMountpoint through the dispatcher: one its
// handler answers (STATFS) runs that handler, and a change is refused.
TEST_F(DirCacheFSTest, ARequestOnAMountpointIsServedAsItsEmptyDirectory) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  ctx_.mountpoints.names.insert("mp");
  Start();
  auto [lookup, entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(lookup.error, 0);
  uint64_t mp = entry.nodeid;
  EXPECT_EQ(Send(FUSE_STATFS, mp, "").error, 0);
  EXPECT_EQ(Mkdir(static_cast<InodeId>(mp), "x").first.error, -EROFS);
  auto dir = static_cast<InodeId>(mp);
  // A listing goes on from the offset it got to, and so ends.
  for (bool plus : {false, true}) {
    SCOPED_TRACE(plus);
    EXPECT_THAT(List(dir, plus), IsOkAndHolds(ElementsAre(".", "..")));
    EXPECT_THAT(List(dir, plus, 1), IsOkAndHolds(ElementsAre("..")));
    EXPECT_THAT(List(dir, plus, 2), IsOkAndHolds(IsEmpty()));
  }
  EXPECT_EQ(Lookup(dir, "..").second.nodeid, uint64_t{kRootInode});
  // A row that the cache's disk cannot read is an error, and no name missing.
  for (std::string_view name : {".", ".."}) {
    SCOPED_TRACE(name);
    FailsAStatement failure(watch_, 1);
    EXPECT_EQ(Lookup(dir, name).first.error, -ELIBBAD);
    EXPECT_TRUE(failure.failed());
  }
  EXPECT_EQ(Unlink(dir, "x").error, -EROFS);
  Created unnamed = Tmpfile(kRootInode, O_RDWR);
  ASSERT_EQ(unnamed.reply.error, 0);
  EXPECT_EQ(LinkEntry(unnamed.id, dir, "x").first.error, -EROFS);
  // A regular file's requests, which the kernel sends for no directory.
  uint64_t fh = unnamed.fh;
  EXPECT_EQ(Open(dir, O_RDONLY).first.error, -EROFS);
  std::string read;
  AppendBytes(read, fuse_read_in{});
  EXPECT_EQ(Send(FUSE_READ, mp, read).error, -EROFS);
  EXPECT_EQ(Write(dir, fh, "x", 0).error, -EROFS);
  EXPECT_EQ(Fallocate(dir, fh, 0, 0, 1).error, -EROFS);
  EXPECT_EQ(Lseek(dir, fh, 0, SEEK_DATA), -EROFS);
  EXPECT_EQ(CopyFileRange(unnamed.id, fh, dir, fh, 1), -EROFS);
  EXPECT_EQ(Release(unnamed.id, fh).error, 0);
  // Its ACCESS is AccessFailsClosed's.
}

// A name that the backing takes in no directory is told as such, which a mkdir
// of it then says too: the kernel looks the name up first.
// Pinned: NameLimitFactsTest.ANameOverStatfsNamelenIsEnametoolong
// No proof, and none was tried: the names of the mountpoints are a B-tree, and
// the proofs of whole requests leave mountpoints out (harness_read_request.cc).
TEST_F(DirCacheFSTest, AMountpointRefusesANameThatIsTooLong) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  ctx_.mountpoints.names.insert("mp");
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId mp, Id("mp"));
  EXPECT_EQ(Lookup(mp, std::string(ctx_.name_max, 'a')).first.error, -ENOENT);
  EXPECT_EQ(Lookup(mp, std::string(ctx_.name_max + 1, 'a')).first.error,
            -ENAMETOOLONG);
}

// A READDIRPLUS of the root is enough to know a mountpoint by; the same name
// in another directory is no mountpoint.
TEST_F(DirCacheFSTest, AListingKnowsAMountpointByItsNameInTheRootAlone) {
  for (std::string_view name : {"mp", "snaps", "d", "d/mp"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(name), 0755), IsOk());
  }
  FakeSubvolume("snaps");
  ctx_.mountpoints.names = {"mp", "snaps"};
  Start();
  EXPECT_THAT(List(kRootInode, true), IsOkAndHolds(UnorderedElementsAre(
                                          ".", "..", "d", "mp", "snaps")));
  for (std::string_view name : {"mp", "snaps"}) {
    ASSERT_OK_AND_ASSIGN(LookupResult mp, CachedLookup(ctx_, kRootInode, name));
    EXPECT_EQ(Mkdir(mp.id, "x").first.error, -EROFS) << name;
    // Empty, the subvolume too.
    EXPECT_EQ(Opendir(mp.id).error, 0) << name;
    EXPECT_EQ(Lookup(mp.id, "x").first.error, -ENOENT) << name;
  }

  ASSERT_OK_AND_ASSIGN(LookupResult d, CachedLookup(ctx_, kRootInode, "d"));
  EXPECT_THAT(List(d.id, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "mp")));
  ASSERT_OK_AND_ASSIGN(LookupResult below, CachedLookup(ctx_, d.id, "mp"));
  EXPECT_EQ(Mkdir(below.id, "x").first.error, 0);
}

// Nor does a lookup of it there.
TEST_F(DirCacheFSTest, ALookupKnowsAMountpointByItsNameInTheRootAlone) {
  for (std::string_view name : {"d", "d/mp"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(name), 0755), IsOk());
  }
  ctx_.mountpoints.names = {"mp"};
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  auto [lookup, entry] = Lookup(d, "mp");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(Mkdir(static_cast<InodeId>(entry.nodeid), "x").first.error, 0);
}

// A boundary root whose statx reports a time that is no time: the stub keeps
// the times it holds (an existing stub's, from an earlier good statx), a
// warning names the stub and the raw values, and nothing writes the epoch
// over them (russ, 2026-12-01, option (a) of row F1357).
TEST_F(DirCacheFSTest, ABoundaryRootsNotATimeKeepsTheStubsTimes) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  Start();
  FakeSubvolume("mp");
  auto [first, first_entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(first.error, 0);
  ASSERT_GE(first_entry.nodeid, kSubvolumeNodeidBase);
  ASSERT_NE(first_entry.attr.mtime, 0u);
  InodeId stub = static_cast<InodeId>(first_entry.nodeid);

  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, std::vector<std::string>{"mp"}),
              IsOk());
  NotATime().mtime = true;
  AllLogCapture log;
  auto [second, second_entry] = Lookup(kRootInode, "mp");
  NotATime().mtime = false;
  ASSERT_EQ(second.error, 0);
  ASSERT_EQ(second_entry.nodeid, first_entry.nodeid);
  EXPECT_EQ(second_entry.attr.mtime, first_entry.attr.mtime);
  EXPECT_EQ(second_entry.attr.mtimensec, first_entry.attr.mtimensec);
  EXPECT_EQ(second_entry.attr.atime, first_entry.attr.atime);
  EXPECT_EQ(second_entry.attr.ctime, first_entry.attr.ctime);
  EXPECT_EQ(
      log.Count(absl::LogSeverity::kWarning,
                absl::StrCat("boundary stub ", static_cast<uint64_t>(stub),
                             " (mp in directory ", kRootInode,
                             "): the backing root reports a time "
                             "that is no time")),
      1)
      << log.Dump();
  ASSERT_OK_AND_ASSIGN(SubvolumeRow row, GetSubvolume(ctx_, stub));
  EXPECT_THAT(row.attr.times,
              Optional(Field(&StatxTimeSet::mtime, Not(absl::UnixEpoch()))))
      << "no epoch overwrites";
}

// A mount the host makes below the source after the start is not seen: the
// source is read through a clone of its mount, which has no mounts below it,
// so the directory the mount covers is served as itself, and writable
// (CloneSource).
TEST_F(DirCacheFSTest, AMountBelowTheSourceServesTheDirectoryItCovers) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  WriteFile(Path("mp/covered"));
  ino_t covered = InoOf(Path("mp"));
  Start();
  ASSERT_THAT(BackingMount("tmpfs", Path("mp"), "tmpfs", 0, nullptr), IsOk());
  absl::Cleanup unmount = [this] {
    EXPECT_THAT(BackingUmount2(Path("mp"), 0), IsOk());
  };
  WriteFile(Path("mp/on_tmpfs"));

  auto [lookup, entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.attr.ino, covered);
  InodeId mp = static_cast<InodeId>(entry.nodeid);
  EXPECT_THAT(List(mp, false),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "covered")));
  EXPECT_EQ(Mkdir(mp, "made").first.error, 0);
  std::move(unmount).Invoke();
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("mp/made")), IsOk());
}

// --- Boundary stubs -----------------------------------------------------
//
// A subvolume boundary below the source is served as a stub directory:
// listed, looked up as a directory with its subvolume's nodeid, 2^63 plus
// its tree id (as its inode number too), and generation, from its uuid
// (dcfs/subvolume.h), and anything inside it ENOTSUP; renaming it, or a
// rename or link into it, EXDEV.

TEST_F(DirCacheFSTest, BoundaryIsAStubDirectory) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/mp"), 0755), IsOk());
  WriteFile(Path("d/f"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  // After d's row, before its listing.
  SubvolumeIdentity mp = FakeSubvolume("d/mp");
  WriteFile(Path("d/mp/inside"));

  EXPECT_THAT(List(d, false),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "f", "mp")));
  EXPECT_THAT(List(d, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "f", "mp")));
  auto [lookup, entry] = Lookup(d, "mp");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.nodeid, mp.nodeid);
  EXPECT_EQ(entry.attr.ino, entry.nodeid);
  EXPECT_EQ(entry.generation, mp.generation);
  EXPECT_TRUE(S_ISDIR(entry.attr.mode));
  EXPECT_EQ(entry.attr.mode & 07777, 0751u);  // The boundary root's.
  const InodeId stub = static_cast<InodeId>(entry.nodeid);

  // The same stub every time.
  auto [again, entry_again] = Lookup(d, "mp");
  ASSERT_EQ(again.error, 0);
  EXPECT_EQ(entry_again.nodeid, entry.nodeid);
  EXPECT_EQ(entry_again.generation, entry.generation);
  auto [getattr, attr] = Getattr(stub);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(attr.ino, entry.nodeid);
  EXPECT_TRUE(S_ISDIR(attr.mode));
  auto [dotdot, dotdot_entry] = Lookup(stub, "..");
  ASSERT_EQ(dotdot.error, 0);
  EXPECT_EQ(dotdot_entry.nodeid, static_cast<uint64_t>(d));

  // Anything inside: ENOTSUP.
  EXPECT_EQ(Lookup(stub, "inside").first.error, -ENOTSUP);
  EXPECT_EQ(Opendir(stub).error, -ENOTSUP);
  EXPECT_EQ(Mkdir(stub, "x").first.error, -ENOTSUP);
  EXPECT_EQ(Create(stub, "x", O_RDWR | O_CREAT).reply.error, -ENOTSUP);
  EXPECT_EQ(Unlink(stub, "inside").error, -ENOTSUP);
  EXPECT_EQ(Chmod(stub, S_IFDIR | 0700).error, -ENOTSUP);
  EXPECT_EQ(Setxattr(stub, "user.x", "v").error, -ENOTSUP);
  // No xattrs (the kernel asks for its ACLs in permission checks).
  EXPECT_EQ(Getxattr(stub, "system.posix_acl_access").error, -ENODATA);
  // Across it: EXDEV.
  ASSERT_OK_AND_ASSIGN(InodeId f, Id("f", d));
  EXPECT_EQ(Rename(d, "f", stub, "f").error, -EXDEV);
  EXPECT_EQ(Rename(stub, "inside", d, "g").error, -EXDEV);
  EXPECT_EQ(Rename(d, "mp", d, "mp2").error, -EXDEV);
  EXPECT_EQ(Link(f, stub, "f").error, -EXDEV);

  // Nothing reached either side of the boundary.
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("d/mp/inside")), IsOk());
  EXPECT_FALSE(BackingFstatat(DirFd::Cwd(), Path("d/mp/x")).ok());
  EXPECT_FALSE(BackingFstatat(DirFd::Cwd(), Path("d/mp/f")).ok());
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("d/f")), IsOk());
  EXPECT_FALSE(BackingFstatat(DirFd::Cwd(), Path("d/mp2")).ok());
}

// The attributes of a directory that is gone from the backing are asked for in
// vain: a lookup of ".." and an opendir say so.
TEST_F(DirCacheFSTest, ADirectoryThatIsGoneIsStaleToItsDotDot) {
  for (std::string_view dir : {"d", "d/sub", "g", "g/sub"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(dir), 0755), IsOk());
  }
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  ASSERT_OK_AND_ASSIGN(InodeId sub, Id("sub", d));
  ASSERT_OK_AND_ASSIGN(InodeId g, Id("g"));
  ASSERT_OK_AND_ASSIGN(InodeId orphan, Id("sub", g));
  for (std::string_view dir : {"d/sub", "d", "g/sub"}) {
    ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path(dir), AT_REMOVEDIR), IsOk());
  }

  // The parent that the cache has.
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d), IsOk());
  EXPECT_EQ(Lookup(sub, "..").first.error, -ESTALE);
  // One that it asks the backing for.
  ASSERT_THAT(MarkUnknown(ctx_, g, {{"sub"}}), IsOk());
  EXPECT_EQ(Lookup(orphan, "..").first.error, -ESTALE);

  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("g"), AT_REMOVEDIR), IsOk());
  ASSERT_THAT(MarkAttrsUnknown(ctx_, g), IsOk());
  EXPECT_EQ(Opendir(g).error, -ESTALE);
}

// The ".." of a stub is its parent as the backing has it: when the cache does
// not know the parent and the disk fails the read, the lookup fails so.
// No proof, and none was tried: the failure is the disk's, and the answer goes
// through the whole of a lookup and its database.
TEST_F(DirCacheFSTest, AStubsDotDotFailsAsTheReadOfItsParentDoes) {
  for (std::string_view dir : {"d", "d/mp"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(dir), 0755), IsOk());
  }
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeSubvolume("d/mp");
  auto [mp, entry] = Lookup(d, "mp");
  ASSERT_EQ(mp.error, 0);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d), IsOk());
  StatxFailure() = EIO;
  EXPECT_EQ(Lookup(static_cast<InodeId>(entry.nodeid), "..").first.error, -EIO);
}

// Writes inside a subvolume never pass through dcfs: a stub's replies carry
// its root's attributes as they are now, read through a descriptor pinned
// on the root, with no attribute timeout, so that the kernel asks again at
// each stat (formal/subvol_pins.tla, AttrsLive).
TEST_F(DirCacheFSTest, AStubAnswersItsRootsAttributesNow) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  Start();
  FakeSubvolume("mp");
  auto [lookup, entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.attr_valid, 0u);
  EXPECT_EQ(entry.attr_valid_nsec, 0u);
  InodeId stub = static_cast<InodeId>(entry.nodeid);

  // Behind dcfs's back: a file written inside, and the root's mode (which,
  // unlike its times, always differs afterwards).
  WriteFile(Path("mp/written"));
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("mp"), 0700, 0), IsOk());
  ASSERT_OK_AND_ASSIGN(struct stat root,
                       BackingFstatat(DirFd::Cwd(), Path("mp")));
  auto [getattr, attr] = Getattr(stub);
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(attr.ino, entry.nodeid);
  EXPECT_EQ(attr.mode, root.st_mode);
  EXPECT_EQ(attr.size, static_cast<uint64_t>(root.st_size));
  EXPECT_EQ(attr.mtime, static_cast<uint64_t>(root.st_mtim.tv_sec));
  EXPECT_EQ(attr.mtimensec, static_cast<uint32_t>(root.st_mtim.tv_nsec));
  EXPECT_EQ(attr.ctime, static_cast<uint64_t>(root.st_ctim.tv_sec));
  EXPECT_EQ(attr.ctimensec, static_cast<uint32_t>(root.st_ctim.tv_nsec));
  auto [again, again_entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(again.error, 0);
  EXPECT_EQ(again_entry.attr.mode, root.st_mode);
}

// One pin per stub dcfs has handed out, taken by its first entry reply (a
// LOOKUP, a READDIRPLUS entry) and kept until DESTROY, through the kernel's
// FORGETs (so that a stat after the host evicted the root's inode reads
// nothing: F1549, formal/subvol_pins.tla, PinsKept); a reply that did not
// reach the kernel keeps the pin it took, and no stub has more than one.
TEST_F(DirCacheFSTest, AStubIsPinnedUntilDcfsStops) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  Start();
  FakeSubvolume("mp");
  ASSERT_THAT(List(kRootInode, false), IsOk());
  int base = OpenFdCount();
  auto [lookup, entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(lookup.error, 0);
  InodeId stub = static_cast<InodeId>(entry.nodeid);
  EXPECT_EQ(OpenFdCount(), base + 1);
  ASSERT_EQ(Lookup(kRootInode, "mp").first.error, 0);
  ASSERT_EQ(Getattr(stub).first.error, 0);
  EXPECT_EQ(OpenFdCount(), base + 1) << "one pin per stub";
  Forget(stub, 1);
  EXPECT_EQ(OpenFdCount(), base + 1) << "after a FORGET that is not the last";
  Forget(stub, 1);
  EXPECT_EQ(OpenFdCount(), base + 1) << "after the last FORGET";

  ASSERT_EQ(Lookup(kRootInode, "mp").first.error, 0);
  EXPECT_EQ(OpenFdCount(), base + 1) << "a LOOKUP after it reuses the pin";
  Forget(stub, 1);
  EXPECT_EQ(Getattr(stub).first.error, 0);
  EXPECT_EQ(OpenFdCount(), base + 1) << "after a GETATTR of a stub not held";
  fail_next_reply_ = ENOENT;
  Lookup(kRootInode, "mp");
  EXPECT_EQ(OpenFdCount(), base + 1) << "after a LOOKUP reply that failed";
  fail_next_reply_ = ENOENT;
  ASSERT_THAT(List(kRootInode, true), IsOkAndHolds(Contains("mp")));
  EXPECT_EQ(OpenFdCount(), base + 1) << "after a READDIRPLUS reply that failed";

  ASSERT_THAT(List(kRootInode, true), IsOkAndHolds(Contains("mp")));
  EXPECT_EQ(OpenFdCount(), base + 1) << "a READDIRPLUS entry";
  EXPECT_EQ(Send(FUSE_DESTROY, 0, "").error, 0);
  EXPECT_EQ(OpenFdCount(), base) << "after DESTROY";
}

// dcfs never lists a boundary, so it keeps no access time of its own for one:
// the reply has the source's, an earlier one too.
TEST_F(DirCacheFSTest, AStubsAccessTimeIsTheSourcesAlways) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  Start();
  FakeSubvolume("mp");
  auto [lookup, entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(lookup.error, 0);
  SetTimes(Path("mp"), kOldAtimeAgo, kOldMtimeAgo);
  auto [getattr, attr] = Getattr(static_cast<InodeId>(entry.nodeid));
  ASSERT_EQ(getattr.error, 0);
  EXPECT_EQ(absl::FromUnixSeconds(static_cast<int64_t>(attr.atime)),
            BackingAtime(Path("mp")));
}

// A stub not pinned yet whose name no longer holds its subvolume (gone,
// another subvolume, a file) is an out-of-band change: ESTALE, and the
// name is marked unknown, so that the kernel's LOOKUP_REVAL retry finds
// what it holds now. Each change is made after a listing, as the parent's
// own out-of-band change makes the next request relist it.
TEST_F(DirCacheFSTest, AStubWhoseNameNoLongerHoldsItIsStale) {
  for (std::string_view name : {"gone", "other", "file"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(name), 0755), IsOk());
  }
  Start();
  for (std::string_view name : {"gone", "other", "file"}) {
    FakeSubvolume(name);
  }
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  int base = OpenFdCount();
  AllLogCapture log;

  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("gone"), AT_REMOVEDIR),
              IsOk());
  EXPECT_EQ(Lookup(kRootInode, "gone").first.error, -ESTALE);
  EXPECT_EQ(Cached(kRootInode, "gone").first, LookupResult::Kind::kUnknown);
  auto [absent, absent_entry] = Lookup(kRootInode, "gone");
  EXPECT_EQ(absent.error, 0);
  EXPECT_EQ(absent_entry.nodeid, 0u) << "a negative entry";

  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("other"), AT_REMOVEDIR),
              IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("other"), 0755), IsOk());
  SubvolumeIdentity other = FakeSubvolume("other");
  EXPECT_EQ(Lookup(kRootInode, "other").first.error, -ESTALE);
  auto [now, now_entry] = Lookup(kRootInode, "other");
  ASSERT_EQ(now.error, 0);
  EXPECT_EQ(now_entry.nodeid, other.nodeid);
  EXPECT_EQ(now_entry.generation, other.generation);
  Forget(static_cast<InodeId>(now_entry.nodeid), 1);

  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("file"), AT_REMOVEDIR),
              IsOk());
  WriteFile(Path("file"));
  EXPECT_EQ(Lookup(kRootInode, "file").first.error, -ESTALE);
  auto [file, file_entry] = Lookup(kRootInode, "file");
  ASSERT_EQ(file.error, 0);
  EXPECT_TRUE(S_ISREG(file_entry.attr.mode));

  EXPECT_EQ(OpenFdCount(), base + 1) << "the pin of the new subvolume";
  EXPECT_EQ(
      log.Count(absl::LogSeverity::kWarning, "no longer holds its subvolume"),
      3)
      << log.Dump();
}

// A READDIRPLUS that meets a stub whose name no longer holds its subvolume
// (PinBoundary: ESTALE, the name marked unknown) lists it as a READDIR
// would, from its row, with no entry for the kernel to link (nodeid 0), and
// goes on with the rest: getdents is not retried, so failing it would lose
// the listing. A lookup of the name then finds what it holds now.
TEST_F(DirCacheFSTest, AReaddirplusMeetingAMovedStubListsItPlainly) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  WriteFile(Path("a"));
  WriteFile(Path("z"));
  Start();
  SubvolumeIdentity mp = FakeSubvolume("mp");
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  ASSERT_THAT(BackingUnlinkat(DirFd::Cwd(), Path("mp"), AT_REMOVEDIR), IsOk());
  WriteFile(Path("mp"));  // behind dcfs's back

  AllLogCapture log;
  ASSERT_OK_AND_ASSIGN(auto entries, PlusEntries(kRootInode));
  EXPECT_EQ(log.Count(absl::LogSeverity::kWarning, "could not be read again"),
            0)
      << "no read failed: " << log.Dump();
  EXPECT_THAT(entries,
              ElementsAre(Key("."), Key(".."), Key("a"), Key("mp"), Key("z")));
  EXPECT_EQ(entries["mp"].nodeid, 0u) << "nothing for the kernel to link";
  EXPECT_EQ(entries["mp"].attr.ino, mp.nodeid) << "the row's, as READDIR's";
  EXPECT_EQ(Cached(kRootInode, "mp").first, LookupResult::Kind::kUnknown);
  auto [lookup, entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_TRUE(S_ISREG(entry.attr.mode));
}

// A pinned stub's root is checked live before each reply, by reopening its
// handle (CheckPinLive; russ, 2026-12-15: "Check on each stat,
// accept residue"). ESTALE means it is gone: the pin goes, the name is
// marked unknown, and the reply is ESTALE, as for any name that changed.
// Any other error (EMFILE here) says nothing of the subvolume: it comes
// back as it is, and the pin stays.
TEST_F(DirCacheFSTest, APinnedStubIsCheckedLiveBeforeEachReply) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  Start();
  FakeSubvolume("mp");
  ASSERT_THAT(List(kRootInode, false), IsOk());
  int base = OpenFdCount();
  auto [lookup, entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(lookup.error, 0);
  InodeId stub = static_cast<InodeId>(entry.nodeid);
  ASSERT_EQ(OpenFdCount(), base + 1);

  OpenByHandleFailures() = {EMFILE};
  EXPECT_EQ(Getattr(stub).first.error, -EMFILE);
  EXPECT_EQ(OpenFdCount(), base + 1) << "the pin stays";
  EXPECT_EQ(Cached(kRootInode, "mp").first, LookupResult::Kind::kRefused);
  EXPECT_EQ(Getattr(stub).first.error, 0);

  AllLogCapture log;
  OpenByHandleFailures() = {ESTALE};
  EXPECT_EQ(Getattr(stub).first.error, -ESTALE);
  EXPECT_EQ(OpenFdCount(), base) << "the pin goes";
  EXPECT_EQ(Cached(kRootInode, "mp").first, LookupResult::Kind::kUnknown);
  EXPECT_EQ(
      log.Count(absl::LogSeverity::kWarning, "no longer holds its subvolume"),
      1)
      << log.Dump();
}

// A root moved out of SOURCE behind dcfs's back still lives, so its pin
// still answers; dcfs learns its name is gone from a listing of the
// parent, which drops the stub's row. From then on the stub is ESTALE and
// its pin is gone, through a GETATTR or any request on it
// (formal/subvol_pins.tla, UnlistedNotServed).
TEST_F(DirCacheFSTest, AStubsPinGoesOnceAListingFindsItGone) {
  for (std::string_view name : {"a", "b"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(name), 0755), IsOk());
  }
  Start();
  FakeSubvolume("a");
  FakeSubvolume("b");
  ASSERT_THAT(List(kRootInode, false), IsOk());
  int base = OpenFdCount();
  absl::btree_map<std::string, InodeId> stubs;
  for (std::string_view name : {"a", "b"}) {
    auto [lookup, entry] = Lookup(kRootInode, name);
    ASSERT_EQ(lookup.error, 0);
    stubs[std::string(name)] = static_cast<InodeId>(entry.nodeid);
    ASSERT_THAT(BackingRenameat2(DirFd::Cwd(), Path(name), DirFd::Cwd(),
                                 absl::StrCat(source_, "-moved-", name), 0),
                IsOk());
  }
  absl::Cleanup moved = [this] {
    for (std::string_view name : {"a", "b"}) {
      RemoveAll(absl::StrCat(source_, "-moved-", name));
    }
  };
  EXPECT_EQ(Getattr(stubs["a"]).first.error, 0) << "the pin still answers";
  ASSERT_THAT(ForgetNegativeDentries(ctx_, kRootInode), IsOk());
  EXPECT_THAT(List(kRootInode, false),
              IsOkAndHolds(UnorderedElementsAre(".", "..")));
  EXPECT_EQ(OpenFdCount(), base + 2);
  EXPECT_EQ(Getattr(stubs["a"]).first.error, -ESTALE);
  EXPECT_EQ(OpenFdCount(), base + 1);
  EXPECT_EQ(Opendir(stubs["b"]).error, -ESTALE);
  EXPECT_EQ(OpenFdCount(), base);
}

// Inode 2 is a btrfs snapshot's placeholder of a nested subvolume only on
// btrfs: ext4's root directory is inode 2 too (fs/ext4/ext4.h:
// EXT4_ROOT_INO). A boundary of inode 2 on another filesystem is a
// subvolume like any other, its identity asked of it.
TEST_F(DirCacheFSTest, InodeTwoIsAPlaceholderOnlyOnBtrfs) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("p"), 0755), IsOk());
  Start();
  SubvolumeIdentity p = FakeSubvolume("p");
  FakeInodeNumbers()[InoOf(Path("p"))] = 2;
  auto [lookup, entry] = Lookup(kRootInode, "p");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.nodeid, p.nodeid);
  EXPECT_EQ(entry.generation, p.generation);
}

// Where an NFS client would mount another export (STATX_ATTR_AUTOMOUNT): the
// listing shows a stub with a number of dcfs's own and the attributes the probe
// read, and every later request for it is answered without the server.
TEST_F(DirCacheFSTest, AnAutomountPointIsAStubAnsweredFromTheCache) {
  constexpr mode_t kMode = 0751;
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("share"), kMode), IsOk());
  WriteFile(Path("f"));
  FakeAutomounts().insert(InoOf(Path("share")));
  Start();
  EXPECT_THAT(List(kRootInode, true),
              IsOkAndHolds(UnorderedElementsAre(".", "..", "f", "share")));

  BackingCalls served;
  observers_->Add(&served);
  auto [lookup, entry] = Lookup(kRootInode, "share");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_GE(entry.nodeid, kPlaceholderNodeidBase);
  EXPECT_NE(entry.generation, 0U);
  EXPECT_EQ(entry.attr.mode, S_IFDIR | kMode);
  EXPECT_EQ(entry.attr.ino, entry.nodeid);
  EXPECT_NE(entry.entry_valid, 0U);
  EXPECT_NE(entry.attr_valid, 0U);
  InodeId stub = static_cast<InodeId>(entry.nodeid);
  auto [getattr, attr] = Getattr(stub);
  EXPECT_EQ(getattr.error, 0);
  EXPECT_EQ(attr.mode, S_IFDIR | kMode);
  EXPECT_EQ(Lookup(stub, "inside").first.error, -ENOTSUP);
  observers_->Remove(&served);
  EXPECT_THAT(served.calls, IsEmpty());
}

// The start's look at the names of mountpoints: a directory is told by
// its handle, another filesystem's is only that, and nothing else will do.
TEST_F(DirCacheFSTest, AMountpointsNameIsADirectory) {
  AssertMayWaitForDisk();
  for (std::string_view name : {"plain", "share", "sub"}) {
    ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path(name), 0755), IsOk());
  }
  WriteFile(Path("file"));
  Start();
  FakeAutomounts().insert(InoOf(Path("share")));
  FakeSubvolume("sub");
  ASSERT_OK_AND_ASSIGN(FileDescriptor source, OpenSource());
  std::string names[] = {"plain", "share", "sub"};
  ASSERT_OK_AND_ASSIGN(
      MountpointsOnBacking found,
      CheckMountpointsOnBacking(ctx_.filesystem, source, names));
  EXPECT_TRUE(found["plain"].has_value());
  EXPECT_FALSE(found["share"].has_value());
  EXPECT_FALSE(found["sub"].has_value());
  for (std::string name : {"file", "nothing"}) {
    EXPECT_THAT(
        CheckMountpointsOnBacking(ctx_.filesystem, source, {&name, 1}).status(),
        StatusIs(absl::StatusCode::kInvalidArgument,
                 HasSubstr("must name a directory")))
        << name;
  }
  StatxFailure() = EIO;
  EXPECT_EQ(
      StatusToErrno(
          CheckMountpointsOnBacking(ctx_.filesystem, source, names).status()),
      EIO);
}

// What is exported below SOURCE changes only behind dcfs (manual, "Network
// backings"): a point that is a directory again stays a stub until the
// directory above is listed again.
TEST_F(DirCacheFSTest, AnAutomountPointStaysAStubUntilTheNextListing) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("share"), 0755), IsOk());
  WriteFile(Path("share/inside"));
  FakeAutomounts().insert(InoOf(Path("share")));
  Start();
  auto [listed, stub] = Lookup(kRootInode, "share");
  ASSERT_EQ(listed.error, 0);
  ASSERT_GE(stub.nodeid, kPlaceholderNodeidBase);

  FakeAutomounts().clear();
  auto [again, still] = Lookup(kRootInode, "share");
  ASSERT_EQ(again.error, 0);
  EXPECT_EQ(still.nodeid, stub.nodeid);
  EXPECT_EQ(still.generation, stub.generation);

  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, false), IsOk());
  ASSERT_THAT(ForgetNegativeDentries(ctx_, kRootInode), IsOk());
  ASSERT_THAT(List(kRootInode, true), IsOk());
  auto [relisted, directory] = Lookup(kRootInode, "share");
  ASSERT_EQ(relisted.error, 0);
  EXPECT_LT(directory.nodeid, kSubvolumeNodeidBase);
  InodeId share = static_cast<InodeId>(directory.nodeid);
  EXPECT_EQ(Lookup(share, "inside").first.error, 0);
  EXPECT_EQ(Getattr(static_cast<InodeId>(stub.nodeid)).first.error, -ESTALE);
}

// A placeholder is made at each LOOKUP of its name, its atime its parent's
// then, and kept until the kernel forgets it: a GETATTR in between answers
// the instance the lookup made, as btrfs answers a held one
// (kernel_facts_btrfs_subvol_test's AHeldPlaceholderIsNotMadeAnew).
TEST_F(DirCacheFSTest, APlaceholderIsMadeAtEachLookupAndKeptBetween) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("p"), 0755), IsOk());
  Start();
  FakePlaceholder("p");
  // chosen: atimes no clock gives now.
  constexpr int64_t kFirstAtime = 1000000000;
  constexpr int64_t kSecondAtime = 1100000000;
  absl::Time first_atime = absl::FromUnixSeconds(kFirstAtime);
  absl::Time second_atime = absl::FromUnixSeconds(kSecondAtime);
  ASSERT_EQ(SetAtime(kRootInode, first_atime).error, 0);
  auto [lookup, entry] = Lookup(kRootInode, "p");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_GE(entry.nodeid, kPlaceholderNodeidBase);
  InodeId p = static_cast<InodeId>(entry.nodeid);
  EXPECT_EQ(entry.attr.atime, uint64_t{kFirstAtime});
  EXPECT_EQ(entry.entry_valid, 0U) << "each walk looks it up again";
  EXPECT_EQ(entry.entry_valid_nsec, 0U);

  ASSERT_EQ(SetAtime(kRootInode, second_atime).error, 0);
  auto [held, attr] = Getattr(p);
  ASSERT_EQ(held.error, 0);
  EXPECT_EQ(attr.atime, uint64_t{kFirstAtime})
      << "the instance the lookup made";
  EXPECT_EQ(attr.ctime, entry.attr.ctime);
  EXPECT_EQ(attr.ctimensec, entry.attr.ctimensec);

  auto [again, next] = Lookup(kRootInode, "p");
  ASSERT_EQ(again.error, 0);
  EXPECT_EQ(next.attr.atime, uint64_t{kSecondAtime}) << "a new instance";
  // The kernel's held inode follows the newest lookup's instance: the
  // documented gap (DirCacheFS::placeholders_).
  auto [after, newest] = Getattr(p);
  ASSERT_EQ(after.error, 0);
  EXPECT_EQ(newest.atime, uint64_t{kSecondAtime});
  EXPECT_EQ(newest.ctime, next.attr.ctime);
  EXPECT_EQ(newest.ctimensec, next.attr.ctimensec);
  // The kernel forgets both lookups: the next GETATTR's instance is new.
  Forget(p, 2);
  ASSERT_EQ(SetAtime(kRootInode, first_atime).error, 0);
  EXPECT_EQ(Getattr(p).second.atime, uint64_t{kFirstAtime});
}

// A held placeholder keeps its instance when the ids that a stat shows for an
// owner with no mapping change, and shows its parent's owner by the new ones.
TEST_F(DirCacheFSTest, AHeldPlaceholderFollowsItsParentsOwner) {
  constexpr uid_t kOwner = 5;             // chosen: not the root's
  constexpr uid_t kFormerly = 4000;       // chosen
  constexpr int64_t kAtime = 1000000000;  // chosen: no clock gives it now
  ASSERT_THAT(BackingMkdirat(DirFd::kCwd, Path("p"), 0755), IsOk());
  Start();
  FakePlaceholder("p");
  ASSERT_EQ(SetAtime(kRootInode, absl::FromUnixSeconds(kAtime)).error, 0);
  auto [lookup, entry] = Lookup(kRootInode, "p");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_EQ(SetAtime(kRootInode, absl::FromUnixSeconds(kAtime + 1)).error, 0);
  // As if the settings had been others, and the owner had shown otherwise.
  ASSERT_THAT(BackingFchownat(DirFd::kCwd, source_, kOwner, kOwner, 0), IsOk());
  id_map_ = std::string(kIdMapNotShown);
  ASSERT_THAT(SetNoAtime(mounts_), IsOk());
  ctx_.overflow_ids = {.uid = kFormerly, .gid = kFormerly};
  for (int i = 0; i < 2; ++i) {
    auto [held, attr] = Getattr(static_cast<InodeId>(entry.nodeid));
    ASSERT_EQ(held.error, 0);
    EXPECT_EQ(attr.uid, kOwner);
    EXPECT_EQ(attr.gid, kOwner);
    EXPECT_EQ(attr.atime, uint64_t{kAtime});
    EXPECT_EQ(attr.ctime, entry.attr.ctime);
    EXPECT_EQ(attr.ctimensec, entry.attr.ctimensec);
  }
}

// A placeholder instance made for a reply that never counted a lookup (a
// LOOKUP or READDIRPLUS reply the kernel no longer waited for, a GETATTR of
// a nodeid it holds no lookup of) is dropped again (SettlePlaceholder): the
// next GETATTR makes a new one, from the parent's atime then, where a kept
// instance would answer the old atime for as long as dcfs runs, as btrfs
// makes a placeholder anew at each instantiation.
class UnheldPlaceholderTest : public DirCacheFSTest {
 protected:
  // chosen: atimes no clock gives now.
  static constexpr int64_t kFirstAtime = 1000000000;
  static constexpr int64_t kSecondAtime = 1100000000;

  // The placeholder `p`, its nodeid known and no lookup of it held, and the
  // root's atime the first one.
  InodeId StartWithAnUnheldPlaceholder() {
    EXPECT_THAT(BackingMkdirat(DirFd::Cwd(), Path("p"), 0755), IsOk());
    Start();
    FakePlaceholder("p");
    EXPECT_EQ(SetAtime(kRootInode, absl::FromUnixSeconds(kFirstAtime)).error,
              0);
    auto [lookup, entry] = Lookup(kRootInode, "p");
    EXPECT_EQ(lookup.error, 0);
    InodeId p = static_cast<InodeId>(entry.nodeid);
    Forget(p, 1);
    return p;
  }

  // After the instance made, the root's atime moves: a GETATTR then answers
  // the new atime if no instance was kept.
  void ExpectNoInstanceKept(InodeId p) {
    ASSERT_EQ(SetAtime(kRootInode, absl::FromUnixSeconds(kSecondAtime)).error,
              0);
    EXPECT_EQ(Getattr(p).second.atime, uint64_t{kSecondAtime});
  }
};

// A LOOKUP of its own name makes the instance only once its reply reached
// the kernel (Lookup); a LOOKUP of "." of its nodeid, the decode of a handle,
// makes it before.
TEST_F(UnheldPlaceholderTest, ALookupReplyThatFailedKeepsNoInstance) {
  InodeId p = StartWithAnUnheldPlaceholder();
  fail_next_reply_ = ENOENT;
  Lookup(p, ".");
  ExpectNoInstanceKept(p);
}

// A LOOKUP of a held placeholder's name whose reply fails leaves the held
// instance: the new one replaces it only once its reply reached the kernel
// (Lookup's insert_or_assign), as btrfs keeps a held one.
TEST_F(UnheldPlaceholderTest, ALostLookupReplyKeepsTheHeldInstance) {
  InodeId p = StartWithAnUnheldPlaceholder();
  ASSERT_EQ(Lookup(kRootInode, "p").first.error, 0);  // held again
  ASSERT_EQ(SetAtime(kRootInode, absl::FromUnixSeconds(kSecondAtime)).error, 0);
  fail_next_reply_ = ENOENT;
  Lookup(kRootInode, "p");
  EXPECT_EQ(Getattr(p).second.atime, uint64_t{kFirstAtime})
      << "the held instance";
}

TEST_F(UnheldPlaceholderTest, AReaddirplusReplyThatFailedKeepsNoInstance) {
  InodeId p = StartWithAnUnheldPlaceholder();
  fail_next_reply_ = ENOENT;
  ASSERT_THAT(List(kRootInode, true), IsOkAndHolds(Contains("p")));
  ExpectNoInstanceKept(p);
}

TEST_F(UnheldPlaceholderTest, AGetattrOfAnUnheldNodeidKeepsNoInstance) {
  InodeId p = StartWithAnUnheldPlaceholder();
  ASSERT_EQ(Getattr(p).first.error, 0);
  ExpectNoInstanceKept(p);
}

// A LOOKUP of a held placeholder's name that fails (here its parent's
// refresh) leaves the instance the kernel holds, as btrfs keeps a held one:
// only a lookup whose reply reaches the kernel makes a new one.
TEST_F(DirCacheFSTest, AFailedLookupKeepsAPlaceholdersInstance) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("p"), 0755), IsOk());
  Start();
  FakePlaceholder("p");
  // chosen: an atime no clock gives now.
  constexpr int64_t kLaterAtime = 1100000000;
  auto [lookup, entry] = Lookup(kRootInode, "p");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_GE(entry.nodeid, kPlaceholderNodeidBase);
  InodeId p = static_cast<InodeId>(entry.nodeid);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, kRootInode), IsOk());
  // An error at which the kernel keeps the name.
  StatxFailure() = ENOMEM;
  ASSERT_EQ(Lookup(kRootInode, "p").first.error, -ENOMEM);
  StatxFailure() = 0;
  ASSERT_EQ(SetAtime(kRootInode, absl::FromUnixSeconds(kLaterAtime)).error, 0);
  auto [held, attr] = Getattr(p);
  ASSERT_EQ(held.error, 0);
  EXPECT_EQ(attr.atime, entry.attr.atime);
  EXPECT_EQ(attr.atimensec, entry.attr.atimensec);
  EXPECT_EQ(attr.ctime, entry.attr.ctime);
  EXPECT_EQ(attr.ctimensec, entry.attr.ctimensec);
}

// A placeholder's atime is its parent's as dcfs replies it: when that is no
// time (a nanosecond field of a second or more), the placeholder's is the
// same, as btrfs copies the field (fs/btrfs/inode.c:new_simple_dir), and
// its ctime and mtime are now.
TEST_F(DirCacheFSTest, APlaceholderTakesItsParentsAtimeAsReplied) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("p"), 0755), IsOk());
  Start();
  FakePlaceholder("p");
  ASSERT_THAT(MarkAttrsUnknown(ctx_, kRootInode), IsOk());
  NotATime().atime = true;
  auto [lookup, entry] = Lookup(kRootInode, "p");
  ASSERT_EQ(lookup.error, 0);
  ASSERT_GE(entry.nodeid, kPlaceholderNodeidBase);
  EXPECT_EQ(entry.attr.atimensec, kNotATimeNanoseconds);
  EXPECT_LT(entry.attr.ctimensec, kNotATimeNanoseconds);
  EXPECT_EQ(entry.attr.mtime, entry.attr.ctime);
  EXPECT_EQ(entry.attr.mtimensec, entry.attr.ctimensec);
}

// A placeholder's attributes need its parent's. A parent whose refresh fails
// leaves the instance that the kernel holds, since an error would have it
// detach what is mounted there; with none held it fails the reply.
TEST_F(DirCacheFSTest, APlaceholderWhoseParentCannotBeReadIsTheHeldOne) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("p"), 0755), IsOk());
  Start();
  FakePlaceholder("p");
  auto [first, entry] = Lookup(kRootInode, "p");
  ASSERT_EQ(first.error, 0);
  ASSERT_GE(entry.nodeid, kPlaceholderNodeidBase);
  ASSERT_THAT(MarkAttrsUnknown(ctx_, kRootInode), IsOk());
  StatxFailure() = EIO;
  auto [again, held] = Lookup(kRootInode, "p");
  EXPECT_EQ(again.error, 0);
  EXPECT_EQ(held.nodeid, entry.nodeid);
  EXPECT_EQ(held.generation, entry.generation);
  EXPECT_EQ(held.attr.ctime, entry.attr.ctime);
  EXPECT_EQ(held.attr.ctimensec, entry.attr.ctimensec);
  EXPECT_EQ(held.entry_valid, 0U) << "each walk looks it up again";
  // The kernel holds none, so nothing is mounted on it.
  Forget(static_cast<InodeId>(entry.nodeid), 2);
  StatxFailure() = EIO;
  EXPECT_EQ(Lookup(kRootInode, "p").first.error, -EIO);
}

// The same of a parent that was renamed, which the cache could not record: it
// has no known name, so its handle's ESTALE does not say that it is gone.
TEST_F(DirCacheFSTest, APlaceholderWhoseParentHasNoNameIsTheHeldOne) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/p"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakePlaceholder("d/p");
  auto [first, entry] = Lookup(d, "p");
  ASSERT_EQ(first.error, 0);
  ASSERT_GE(entry.nodeid, kPlaceholderNodeidBase);
  ASSERT_THAT(db_.Exec("UPDATE dentries SET state = 'unknown', inode = NULL "
                       "WHERE name = CAST('d' AS BLOB)"),
              IsOk());
  ASSERT_THAT(MarkAttrsUnknown(ctx_, d), IsOk());
  OpenByHandleFailures() = {ESTALE};
  auto [again, held] = Lookup(d, "p");
  EXPECT_THAT(OpenByHandleFailures(), IsEmpty());
  EXPECT_EQ(again.error, 0);
  EXPECT_EQ(held.nodeid, entry.nodeid);
}

// A boundary whose subvolume cannot be read (BTRFS_IOC_GET_SUBVOL_INFO
// fails) is left unknown, with the ioctl's errno for a lookup of it, and
// the rest of the listing is served: the most useful answer. The listing is
// not complete (its one name is unknown), so a readdir is EAGAIN.
TEST_F(DirCacheFSTest, ABoundaryWhoseSubvolumeCannotBeReadIsLeftUnknown) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  WriteFile(Path("f"));
  Start();
  FakeSubvolume("mp");
  FsIoctl() = {.enabled = true,
               .cmd = static_cast<uint32_t>(BTRFS_IOC_GET_SUBVOL_INFO),
               .err = EIO};
  auto [lookup, entry] = Lookup(kRootInode, "f");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.attr.ino, InoOf(Path("f")));
  EXPECT_EQ(Cached(kRootInode, "f").first, LookupResult::Kind::kFound);
  EXPECT_EQ(Cached(kRootInode, "mp").first, LookupResult::Kind::kUnknown);
  EXPECT_EQ(Lookup(kRootInode, "mp").first.error, -EIO);
  EXPECT_EQ(Cached(kRootInode, "mp").first, LookupResult::Kind::kUnknown);
  EXPECT_THAT(IsDirComplete(ctx_, kRootInode), IsOkAndHolds(false));
  // It is listed all the same, as natively.
  for (bool plus : {false, true}) {
    EXPECT_THAT(List(kRootInode, plus),
                IsOkAndHolds(ElementsAre(".", "..", "f", "mp")));
  }

  // Once it can be read, it is the stub it is.
  FsIoctl() = {};
  auto [later, stub] = Lookup(kRootInode, "mp");
  ASSERT_EQ(later.error, 0);
  EXPECT_GE(stub.nodeid, kSubvolumeNodeidBase);
}

// Every refused operation on a stub, with its errno (review L2): removing
// it is EBUSY (as for a mount point), linking it EXDEV, and anything
// inside it ENOTSUP.
TEST_F(DirCacheFSTest, EveryOperationOnAStubIsRefused) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d/mp"), 0755), IsOk());
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  FakeSubvolume("d/mp");
  auto [lookup, entry] = Lookup(d, "mp");
  ASSERT_EQ(lookup.error, 0);
  const InodeId stub = static_cast<InodeId>(entry.nodeid);
  auto name = [](std::string_view n) {
    std::string body(n);
    body.push_back('\0');
    return body;
  };
  EXPECT_EQ(Send(FUSE_RMDIR, static_cast<uint64_t>(d), name("mp")).error,
            -EBUSY);
  EXPECT_EQ(Unlink(d, "mp").error, -EBUSY);
  EXPECT_EQ(Link(stub, d, "mp2").error, -EXDEV);
  EXPECT_EQ(Send(FUSE_READLINK, static_cast<uint64_t>(stub), "").error,
            -ENOTSUP);
  struct fuse_mknod_in mknod = {};
  mknod.mode = S_IFIFO | kFileMode;
  std::string mknod_body;
  AppendBytes(mknod_body, mknod);
  mknod_body.append(name("fifo"));
  EXPECT_EQ(Send(FUSE_MKNOD, static_cast<uint64_t>(stub), mknod_body).error,
            -ENOTSUP);
  EXPECT_EQ(Send(FUSE_SYMLINK, static_cast<uint64_t>(stub),
                 name("link") + name("target"))
                .error,
            -ENOTSUP);
  EXPECT_EQ(Send(FUSE_RMDIR, static_cast<uint64_t>(stub), name("x")).error,
            -ENOTSUP);
  EXPECT_EQ(ErrnoOf(List(stub, false).status()), ENOTSUP);
  EXPECT_EQ(ErrnoOf(List(stub, true).status()), ENOTSUP);
  EXPECT_EQ(Fsyncdir(stub).error, -ENOTSUP);
  EXPECT_EQ(
      Send(FUSE_REMOVEXATTR, static_cast<uint64_t>(stub), name("user.x")).error,
      -ENOTSUP);
  EXPECT_EQ(Ioctl(stub, FS_IOC_GETFLAGS, "", sizeof(int), FUSE_IOCTL_DIR).error,
            -ENOTTY);
  EXPECT_EQ(Tmpfile(stub, O_RDWR).reply.error, -ENOTSUP);
  // Its reads are answered.
  EXPECT_EQ(Send(FUSE_STATFS, static_cast<uint64_t>(stub), "").error, 0);
  struct fuse_getxattr_in list = {};
  std::string list_body;
  AppendBytes(list_body, list);
  EXPECT_EQ(Send(FUSE_LISTXATTR, static_cast<uint64_t>(stub), list_body).error,
            0);
  EXPECT_THAT(BackingFstatat(DirFd::Cwd(), Path("d/mp")), IsOk());
}

// A stub whose row is gone (its dentry relisted or recovered) is a stale
// nodeid: ESTALE, so the kernel's path walk retries with LOOKUP_REVAL and
// finds what the name is now, rather than ENOTSUP (review L3).
TEST_F(DirCacheFSTest, AGoneStubIsStale) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  Start();
  FakeSubvolume("mp");
  auto [lookup, entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(lookup.error, 0);
  const InodeId stub = static_cast<InodeId>(entry.nodeid);
  // Relisted as something else (here: gone).
  ASSERT_THAT(SetNegative(ctx_, kRootInode, "mp"), IsOk());
  EXPECT_EQ(Lookup(stub, "x").first.error, -ESTALE);
  EXPECT_EQ(Opendir(stub).error, -ESTALE);
  EXPECT_EQ(Mkdir(stub, "x").first.error, -ESTALE);
  EXPECT_EQ(Rename(kRootInode, "a", stub, "a").error, -ESTALE);
}

// The stub's nodeid is recorded with its dentry: a lookup resolved by a
// single probe (an unknown name in a complete listing) gets a stub, and a
// name that is no longer a boundary drops it (the old nodeid is stale).
TEST_F(DirCacheFSTest, BoundaryStubIsRecordedWithItsDentry) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp"), 0755), IsOk());
  WriteFile(Path("a"));
  Start();
  FakeSubvolume("mp");
  ASSERT_THAT(ListAndProbe(ctx_, kRootInode), IsOk());
  auto [first, first_entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(first.error, 0);
  ASSERT_GE(first_entry.nodeid, kSubvolumeNodeidBase);

  // Forgotten and probed again: the same stub, refreshed in place.
  ASSERT_THAT(MarkUnknown(ctx_, kRootInode, std::vector<std::string>{"mp"}),
              IsOk());
  ASSERT_EQ(Cached(kRootInode, "mp").first, LookupResult::Kind::kUnknown);
  auto [second, second_entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(second.error, 0);
  EXPECT_EQ(second_entry.nodeid, first_entry.nodeid);
  EXPECT_EQ(second_entry.generation, first_entry.generation);
  EXPECT_EQ(Cached(kRootInode, "mp").first, LookupResult::Kind::kRefused);

  // Once the name is no longer a boundary, the stub goes with the refusal.
  FakeSubvolumes().clear();
  ASSERT_THAT(MarkDirComplete(ctx_, kRootInode, false), IsOk());
  ASSERT_THAT(ForgetNegativeDentries(ctx_, kRootInode), IsOk());
  auto [plain, plain_entry] = Lookup(kRootInode, "mp");
  ASSERT_EQ(plain.error, 0);
  EXPECT_LT(plain_entry.nodeid, kSubvolumeNodeidBase);
  EXPECT_EQ(plain_entry.attr.ino, InoOf(Path("mp")));
  // The old stub's nodeid is stale now.
  EXPECT_EQ(Getattr(static_cast<InodeId>(second_entry.nodeid)).first.error,
            -ESTALE);
}

// An out-of-band change in a directory holding two boundaries forgets
// their refusals (ForgetNegativeDentries, before its relisting): each
// stub's nodeid still answers for its own boundary meanwhile, and the
// names refused again, in the other order, keep their nodeids and
// generations; no nodeid passes to the other boundary
// (formal/known_bugs/lifetime_stub_nodeid_reused, fixed).
TEST_F(DirCacheFSTest, ForgottenStubsKeepTheirNodeids) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp1"), 0755), IsOk());
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("mp2"), 0755), IsOk());
  Start();
  FakeSubvolume("mp1");
  FakeSubvolume("mp2");
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("mp1"), 0700, 0), IsOk());
  ASSERT_THAT(BackingFchmodat(DirFd::Cwd(), Path("mp2"), 0755, 0), IsOk());
  auto [l1, e1] = Lookup(kRootInode, "mp1");
  auto [l2, e2] = Lookup(kRootInode, "mp2");
  ASSERT_EQ(l1.error, 0);
  ASSERT_EQ(l2.error, 0);
  ASSERT_NE(e1.nodeid, e2.nodeid);
  const InodeId stub1 = static_cast<InodeId>(e1.nodeid);
  const InodeId stub2 = static_cast<InodeId>(e2.nodeid);

  ASSERT_THAT(ForgetNegativeDentries(ctx_, kRootInode), IsOk());
  auto [g1, a1] = Getattr(stub1);
  ASSERT_EQ(g1.error, 0);
  EXPECT_EQ(a1.mode & 07777, 0700u);

  auto [m2, f2] = Lookup(kRootInode, "mp2");
  auto [m1, f1] = Lookup(kRootInode, "mp1");
  ASSERT_EQ(m2.error, 0);
  ASSERT_EQ(m1.error, 0);
  EXPECT_EQ(f1.nodeid, e1.nodeid);
  EXPECT_EQ(f1.generation, e1.generation);
  EXPECT_EQ(f2.nodeid, e2.nodeid);
  EXPECT_EQ(f2.generation, e2.generation);
  auto [h1, b1] = Getattr(stub1);
  auto [h2, b2] = Getattr(stub2);
  ASSERT_EQ(h1.error, 0);
  ASSERT_EQ(h2.error, 0);
  EXPECT_EQ(b1.mode & 07777, 0700u);
  EXPECT_EQ(b2.mode & 07777, 0755u);
}

// Backing inode numbers at or above 2^63 are the stubs' (and, from Phase
// 14, nodeids are backing inode numbers): an object with one is refused,
// ENOTSUP, not served under a nodeid a stub may hold.
TEST_F(DirCacheFSTest, BackingInodeNumbersInTheStubRangeAreRefused) {
  ASSERT_THAT(BackingMkdirat(DirFd::Cwd(), Path("d"), 0755), IsOk());
  WriteFile(Path("d/big"));
  WriteFile(Path("d/small"));
  Start();
  ASSERT_OK_AND_ASSIGN(InodeId d, Id("d"));
  constexpr uint64_t kInTheRange = kSubvolumeNodeidBase + 5;
  FakeInodeNumbers()[InoOf(Path("d/big"))] = kInTheRange;
  AllLogCapture capture;
  EXPECT_EQ(Lookup(d, "big").first.error, -ENOTSUP);
  EXPECT_GE(
      capture.Count(absl::LogSeverity::kError,
                    absl::StrCat("Backing inode number ", kInTheRange, " of ")),
      1)
      << "the ERROR names the number after its label\n"
      << capture.Dump();
  // A READDIRPLUS of d probes every name, so the whole listing is refused (and
  // recorded as nothing: neither name is cached absent).
  EXPECT_EQ(ErrnoOf(List(d, true).status()), ENOTSUP);
  EXPECT_EQ(Cached(d, "big").first, LookupResult::Kind::kUnknown);
  EXPECT_EQ(Cached(d, "small").first, LookupResult::Kind::kUnknown);
  // A lookup probes its own name alone.
  EXPECT_EQ(Lookup(d, "small").first.error, 0);

  // A number below the range is served again.
  FakeInodeNumbers().clear();
  auto [lookup, entry] = Lookup(d, "big");
  ASSERT_EQ(lookup.error, 0);
  EXPECT_EQ(entry.attr.ino, InoOf(Path("d/big")));
}

}  // namespace
}  // namespace dcfs
