// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The changes of an object's attributes on the backing filesystem
// (dcfs/backing.cc: SetAttrFd, as it is, with the switch's callers in
// dcfs/as_caller.h), for crux-llvm, over stand-ins for the kernel's calls that
// are proved against the kernel's own code (attribute_change_stubs.cc,
// tools/kernel_proof/attribute_calls.h).
//
// Proved, for a chmod, a chown of an owner, a group, both or neither, a set of
// the times, a truncate and an ftruncate, on any object with any attributes, by
// a caller of any ids, and for anything that the filesystem refuses: what dcfs
// answers and leaves of the object is what the kernel answers and leaves where
// that caller makes the same call on the backing filesystem itself. So who may
// change what, the setuid and setgid bits and the file capability that go with
// a change, and the times that it sets, are the native ones. A caller other
// than root has any of the capabilities that count (CAP_CHOWN, CAP_FOWNER,
// CAP_FSETID); root may lack CAP_FOWNER and CAP_FSETID in a chown, and
// CAP_FSETID in a truncate or an ftruncate, where /proc may show anyone with it
// or without.
// There anyone may hold it in a user namespace of its own over the object too.
// (That the native call then does as for one of the object's group is read, not
// proved: fs/inode.c:in_group_or_capable.)
//
// A chown and a set of the times are proved too for a caller whose groups dcfs
// does not know (GROUPS_UNKNOWN), whatever the one is that it has beside its
// own.
//
// Chmod, chown, setting times and truncation each make one change here.
//
// An ftruncate goes through the write descriptor that dcfs holds, or else a new
// open: with the first, the file may have become immutable since, and its mount
// read-only.
//
// Proved too, for the removal of privilege that the kernel asks for before a
// write: the setuid and setgid bits and the file capability go exactly as they
// go natively, by the same function of the kernel as before an ftruncate
// (setattr_should_drop_suidgid), so that one of the size that the file has
// stands for the write here, of an append-only file too. Of that dcfs has the
// kernel remove it, by an fallocate that allocates nothing beside a byte that
// has no data yet.
// On another file, if removing its capability fails, the mode stays as it
// was, as when the kernel returns that error from setattr_prepare.
//
// The kernel's FUSE side sends a request once it has done its own part, which
// the harness takes to be:
// - a utimensat has a time to set, and valid ones alone;
// - an ftruncate is of a regular file that was opened to write, and a truncate
//   of one that the permission bits let the caller write to, if by a capability
//   that dcfs does not see; either has FATTR_KILL_SUIDGID exactly if the caller
//   lacks CAP_FSETID;
// - a utimensat of one time alone, to now, is by one who may act as the owner
//   (setattr_prepare). One that a server of files in the kernel asks for may be
//   by anyone: fs/attr.c:notify_change asks for no owner without
//   ATTR_TIMES_SET, which only utimensat(2) has, and then does the same;
// - the truncate of such a server (fs/nfsd/vfs.c:__nfsd_setattr) asks
//   notify_change for what an ftruncate(2) asks for, and comes as a size with
//   the modification time of now;
// - a chown by the owner gives the object to a group that the caller is in, or
//   leaves it its own;
// - a utimensat of both times to now by another than the owner is of an object
//   that the permission bits let the caller write to;
// - a root that lacks another capability was judged there (setattr_prepare),
//   which also took setgid from the mode of its chmod.
//
// Not covered:
// - an ftruncate with no descriptor held (passthrough) of a file that is
//   immutable by then, or on a mount that is read-only by then: the new open
//   asks for both, and it fails where the native one does not
//   (docs/limitations.md);
// - which of the three a request is, and which descriptor is held
//   (harness_setattr.cc); a truncate(2) to 0 of an empty file that is open,
//   which goes as an ftruncate and sets the times (docs/limitations.md);
// - a server of NFS, which checks the caller itself;
// - a request that sets several things, but for the size with the modification
//   time of now; one time alone, to now, of an append-only file, by a server
//   of files in the kernel (refused, where the native one is not:
//   docs/limitations.md); that such a server itself takes no setuid or setgid
//   bit away at a truncate, which the FUSE side asks for;
// - the removal of privilege before a write of a file that is immutable
//   (refused, where the native write is not: docs/limitations.md); a later
//   failure applying the mode after the capability was removed; that an
//   fallocate of an append-only file removes it as a write does (pinned:
//   kernel_facts_test), and that there is an fallocate (docs/limitations.md);
// - a chown or a set of the times by a caller in a user namespace of its own;
// or
//   one with more than one group beside its own;
// - a caller whose groups are not known and that has a capability, which dcfs
//   does not know either, or whose chown is of a setgid file that its group may
//   not run, and that is of the group that dcfs does not know, or is given to
//   it by root (the bit goes, where natively it stays: docs/limitations.md);
// - a limit of a file's size (RLIMIT_FSIZE), which the FUSE side looks at;
// - that the statx, the reopen or the switch fails, or a call after the first
//   of an ftruncate; that the clock moves between two calls;
// - how OpenNode finds the object; that RunAsCaller leaves the thread what the
//   stub says (//tools/parser_proof:run_as_caller_proof_test); and what
//   attribute_calls.h says is not.

#include <fcntl.h>
#include <linux/capability.h>
#include <sys/stat.h>

#include <array>
#include <cerrno>
#include <cstdint>
#include <limits>
#include <optional>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/types/optional_ref.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "fusewire/fuse_wire.h"
#include "tools/kernel_proof/attribute_calls.h"
#include "tools/parser_proof/attribute_change_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_context.h"

namespace dcfs {
namespace {

// The run takes one of these (CALL).
enum class Call {
  kChmod,
  kChown,
  kTimes,
  // By a new open of the file, and through the descriptor that dcfs holds.
  kFtruncate,
  kFtruncateHeld,
  // By a server of files in the kernel, as nfsd.
  kTruncateOfServer,
  kTruncate,
  kWrite
};
constexpr Call kCall = CALL;
constexpr bool kByDescriptor = kCall == Call::kFtruncate ||
                               kCall == Call::kFtruncateHeld ||
                               kCall == Call::kTruncateOfServer;
constexpr bool kResizes = kByDescriptor || kCall == Call::kTruncate;

// Whether dcfs does not know the groups of the caller.
#ifdef GROUPS_UNKNOWN
constexpr bool kGroupsUnknown = true;
#else
constexpr bool kGroupsUnknown = false;
#endif

// chown(2): this id stays as it is.
constexpr uint32_t kNoId = ~uint32_t{0};
// clock_gettime(2): of a time that is one.
constexpr int64_t kNanosecondsPerSecond = 1'000'000'000;

int64_t AnyRefusal(const void *absl_nonnull name) {
  // include/linux/err.h:MAX_ERRNO
  constexpr int64_t kMostErrno = 4095;
  auto refusal = static_cast<int32_t>(Any32(name));
  Assume(refusal <= 0 && refusal >= -kMostErrno);
  return refusal;
}

int64_t AnyCapabilityRemovalRefusal(const AttributeObject &object) {
  // The append-only path has no separate removexattr call.
  if (object.append_only) return 0;
  if (!object.has_capability) {
    return Either("no-capability-support") ? -EOPNOTSUPP : 0;
  }
  int64_t refused = AnyRefusal("capability-removal");
  Assume(refused != -ENODATA && refused != -EOPNOTSUPP);
  return refused;
}

AttributeTime AnyTime(const void *absl_nonnull name) {
  AttributeTime time = {.seconds = static_cast<int64_t>(Any64(name)),
                        .nanoseconds = Any32(name)};
  Assume(time.nanoseconds < kNanosecondsPerSecond);
  return time;
}

uint32_t AnyId(const void *absl_nonnull name) {
  uint32_t id = Any32(name);
  Assume(id != kNoId);
  return id;
}

int64_t AnySize(const void *absl_nonnull name) {
  auto size = static_cast<int64_t>(Any64(name));
  Assume(size >= 0);
  return size;
}

AttributeObject AnyObject() {
  AttributeObject any = {
      .mode = Any32UpTo("mode", std::numeric_limits<uint16_t>::max()),
      .owner = AnyId("owner"),
      .group = AnyId("group"),
      .size = AnySize("size"),
      .atime = AnyTime("atime"),
      .mtime = AnyTime("mtime"),
      .ctime = AnyTime("ctime"),
      .has_capability = Either("has-capability"),
      .immutable = Either("immutable"),
      .append_only = Either("append-only"),
      .verity = Either("verity"),
      .swap = Either("swap"),
      .executed = Either("executed"),
      .mount_refusal = AnyRefusal("mount-refusal"),
      .largest = AnySize("largest"),
      .earliest = static_cast<int64_t>(Any64("earliest")),
      .latest = static_cast<int64_t>(Any64("latest")),
      .whole_seconds = Either("whole-seconds")};
  Assume(any.earliest <= any.latest);
  return any;
}

// Who asks: as dcfs learns of it, the group that it has beside its own, and
// what it holds in a user namespace of its own over the object.
struct Asker {
  Credentials credentials;
  gid_t other_group;
  CapabilitySet in_its_own;
};

void AddAny(CapabilitySet &set, int capability, const void *absl_nonnull name) {
  set = CapabilitySet::FromKernel(set.ToKernel() |
                                  (uint64_t{Either(name)} << capability));
}

Asker AnyAsker() {
  Asker any = {.credentials = {.uid = AnyId("fsuid"),
                               .gid = AnyId("fsgid"),
                               .groups = {},
                               .capabilities = {}},
               .other_group = AnyId("other-group"),
               .in_its_own = {}};
  Credentials &caller = any.credentials;
  caller.groups_unknown = kGroupsUnknown;
  if (!kGroupsUnknown) caller.groups = {any.other_group};
  if (kCall == Call::kChmod) {
    AddAny(any.in_its_own, CAP_FOWNER, "namespaced-fowner");
    AddAny(any.in_its_own, CAP_FSETID, "namespaced-fsetid");
  }
  if (!kGroupsUnknown) {
    AddAny(caller.capabilities, CAP_CHOWN, "chown");
    AddAny(caller.capabilities, CAP_FOWNER, "fowner");
    AddAny(caller.capabilities, CAP_FSETID, "fsetid");
  }
  if (kResizes || kCall == Call::kWrite) {
    caller.cap_fsetid_over_inode = Either("namespaced-fsetid");
  }
  // bedrock/credentials.h: empty for root.
  Assume(caller.uid != 0 || caller.capabilities.ToKernel() == 0);
  if (kCall == Call::kChown) {
    caller.cap_fsetid_wrt_inode = Either("fsetid-over-the-object");
    // It is over every object what a caller holds in the first namespace.
    Assume(caller.cap_fsetid_wrt_inode || !caller.capabilities.Has(CAP_FSETID));
    caller.lacks_cap_fowner = caller.uid == 0 && Either("root-lacks-fowner");
  }
  return any;
}

// The same caller, as the kernel has it.
AttributeCaller ToTheKernel(const Asker &asker) {
  const Credentials &caller = asker.credentials;
  bool root = caller.uid == 0;
  CapabilitySet holds = CapabilitySet::FromKernel(
      caller.capabilities.ToKernel() | asker.in_its_own.ToKernel());
  AttributeCaller native = TheDaemon();
  native.fsuid = caller.uid;
  native.fsgid = caller.gid;
  native.other_group = asker.other_group;
  native.cap_chown = root || holds.Has(CAP_CHOWN);
  native.cap_fowner = root ? !caller.lacks_cap_fowner : holds.Has(CAP_FOWNER);
  native.cap_fsetid = root || holds.Has(CAP_FSETID);
  if (kCall == Call::kChown) native.cap_fsetid = caller.cap_fsetid_wrt_inode;
  // (dcfs hears of it by FATTR_KILL_SUIDGID alone, whatever /proc shows.)
  if (kResizes || kCall == Call::kWrite) {
    native.cap_fsetid = Either("the-kernel-saw-fsetid");
    // In its own user namespace, over the object: that counts as the object's
    // group does (fs/inode.c:in_group_or_capable), and for setgid alone.
    if (caller.cap_fsetid_over_inode) {
      native.other_group = g_attributes.object.group;
    }
  }
  // (A truncate(2) that the bits refuse is not sent, nor a utimensat(2) of both
  // times to now. Of an unknown group dcfs's refusal is another than its own.)
  bool judged = kCall == Call::kTruncate || kGroupsUnknown;
  native.write_refusal = WriteRefusal(g_attributes.object,
                                      judged ? 0 : g_attributes.write_refusal);
  return native;
}

// A time as utimensat(2) takes it: one to set, now, or none.
AttributeTime AnyTimeToSet(const void *absl_nonnull name,
                           const void *absl_nonnull now,
                           const void *absl_nonnull omit) {
  AttributeTime time = AnyTime(name);
  if (Either(now)) time.nanoseconds = UTIME_NOW;
  if (Either(omit)) time.nanoseconds = UTIME_OMIT;
  return time;
}

struct Request {
  uint32_t mode;
  uint32_t owner;
  uint32_t group;
  std::array<AttributeTime, 2> times;
  int64_t size;
};

Request AnyRequest() {
  Request any = {
      .mode = Any32UpTo("asked-mode", std::numeric_limits<uint16_t>::max()),
      .owner = Any32("asked-owner"),
      .group = Any32("asked-group"),
      .times = {AnyTimeToSet("asked-atime", "atime-now", "no-atime"),
                AnyTimeToSet("asked-mtime", "mtime-now", "no-mtime")},
      .size = AnySize("asked-size")};
  // The kernel asks no file system for a utimensat that sets neither.
  Assume(any.times[0].nanoseconds != UTIME_OMIT ||
         any.times[1].nanoseconds != UTIME_OMIT);
  return any;
}

// Whether `request` sets one of the times alone, and to now.
bool SetsOneToNow(const Request &request) {
  int64_t atime = request.times[0].nanoseconds;
  int64_t mtime = request.times[1].nanoseconds;
  return (atime == UTIME_NOW && mtime == UTIME_OMIT) ||
         (atime == UTIME_OMIT && mtime == UTIME_NOW);
}

// Whether `object` is a setgid file that its group may not run, and is of the
// one group of `caller` that dcfs does not know, or root's `request` gives it
// to that one.
bool KeepsSetgidByAnUnknownGroup(const AttributeObject &object,
                                 const AttributeCaller &caller,
                                 const Request &request) {
  uint32_t unknown = caller.other_group;
  return !S_ISDIR(object.mode) &&
         (object.mode & (S_ISGID | S_IXGRP)) == S_ISGID &&
         unknown != caller.fsgid &&
         (object.group == unknown ||
          (caller.fsuid == 0 && request.group == unknown));
}

// Whether `request` has the owner of `object` give it to a group that the owner
// is not in, which the kernel does not send (setattr_prepare).
bool GivesToAnothersGroup(const AttributeObject &object,
                          const AttributeCaller &caller,
                          const Request &request) {
  return caller.fsuid == object.owner && !caller.cap_chown &&
         request.group != kNoId && request.group != object.group &&
         request.group != caller.fsgid && request.group != caller.other_group;
}

int64_t Native(AttributeObject &object, AttributeCaller &caller,
               const Request &request) {
  const AttributeFate &fate = g_attributes.fate;
  switch (kCall) {
    case Call::kChmod:
      return KernelFchmodat2(object, caller, request.mode, 0, fate);
    case Call::kChown:
      return KernelFchownat(object, caller, request.owner, request.group, 0,
                            fate);
    case Call::kTimes:
      return KernelUtimensat(object, caller, &request.times, 0, fate);
    case Call::kTruncate:
      return KernelTruncate(object, caller, request.size, fate);
    case Call::kFtruncate:
    case Call::kFtruncateHeld:
    case Call::kTruncateOfServer:
      return KernelFtruncate(object, caller, /*writable=*/true, request.size,
                             fate);
    case Call::kWrite:
      // setattr_prepare calls security_inode_killpriv before setattr_copy
      // applies the mode (fs/attr.c, Linux v7.3-rc7). commoncap only asks to
      // remove a capability it saw and ignores EOPNOTSUPP.
      if (object.has_capability &&
          g_attributes.remove_capability_refusal != 0) {
        return g_attributes.remove_capability_refusal;
      }
      return KernelWritesRemoval(object, caller, fate);
  }
  __builtin_unreachable();
}

// fs/fuse/dir.c:fuse_do_setattr, iattr_to_fattr
void SetTimes(SetattrRequest &sent, const Request &request) {
  const AttributeTime &atime = request.times[0];
  const AttributeTime &mtime = request.times[1];
  sent.changes.atime = atime.nanoseconds != UTIME_OMIT;
  sent.changes.atime_now = atime.nanoseconds == UTIME_NOW;
  sent.changes.mtime = mtime.nanoseconds != UTIME_OMIT;
  sent.changes.mtime_now = mtime.nanoseconds == UTIME_NOW;
  sent.atime = static_cast<uint64_t>(atime.seconds);
  sent.atimensec = static_cast<uint32_t>(atime.nanoseconds);
  sent.mtime = static_cast<uint64_t>(mtime.seconds);
  sent.mtimensec = static_cast<uint32_t>(mtime.nanoseconds);
}

AttrUpdate Sent(const Request &request, const AttributeCaller &caller,
                const FileDescriptor &writer) {
  AttrUpdate update{.request = {},
                    .truncates_by_path = kCall == Call::kTruncate,
                    .writer = kCall == Call::kFtruncateHeld
                                  ? absl::optional_ref(writer)
                                  : std::nullopt};
  SetattrRequest &sent = update.request;
  if (kCall == Call::kChmod) {
    sent.changes.mode = true;
    sent.mode = request.mode;
  }
  if (kCall == Call::kChown) {
    sent.changes.uid = request.owner != kNoId;
    sent.changes.gid = request.group != kNoId;
    sent.uid = request.owner;
    sent.gid = request.group;
  }
  if (kCall == Call::kTimes) SetTimes(sent, request);
  if (kResizes) {
    sent.changes.size = true;
    sent.size = static_cast<uint64_t>(request.size);
    update.kill_priv = !caller.cap_fsetid;
  }
  if (kCall == Call::kTruncateOfServer) {
    sent.changes.mtime = true;
    sent.changes.mtime_now = true;
  }
  if (kCall == Call::kWrite) {
    update.kill_priv = !caller.cap_fsetid;
    update.remove_capability = true;
  }
  return update;
}

// Before a write, which itself changes the size and the times.
void CheckIsAsPrivileged(const AttributeObject &one,
                         const AttributeObject &other) {
  Check(one.mode == other.mode, "mode");
  Check(one.owner == other.owner && one.group == other.group, "owner");
  Check(one.has_capability == other.has_capability, "capability");
}

void CheckIsTheSame(const AttributeObject &one, const AttributeObject &other) {
  if (kCall == Call::kWrite) {
    CheckIsAsPrivileged(one, other);
    return;
  }
  Check(one.mode == other.mode, "mode");
  Check(one.owner == other.owner && one.group == other.group, "owner");
  Check(one.size == other.size, "size");
  Check(one.atime == other.atime && one.mtime == other.mtime, "times");
  Check(one.ctime == other.ctime, "ctime");
  Check(one.has_capability == other.has_capability, "capability");
}

void Prove() {
  AssertMayWaitForDisk();
  AttributeWorld &world = g_attributes;
  FileDescriptor fd;
  FileDescriptor writer;
  Asker asker = AnyAsker();
  world = {.given = &fd,
           .object = AnyObject(),
           .fate = {.now = AnyTime("now"),
                    .refusal = AnyRefusal("refusal"),
                    .mount_first = Either("mount-first")},
           .write_refusal = AnyRefusal("write-refusal"),
           .has_data = Either("has-data"),
           .data_at = AnySize("data-at"),
           .as = TheDaemon()};
  if (kCall == Call::kWrite) {
    // What a truncate looks at and a write does not.
    Assume(!world.object.verity && !world.object.swap);
    Assume(world.object.append_only || world.fate.refusal == 0);
    world.remove_capability_refusal = AnyCapabilityRemovalRefusal(world.object);
  }
  if (kResizes || kCall == Call::kWrite) Assume(S_ISREG(world.object.mode));
  if (kCall == Call::kFtruncate || kCall == Call::kTruncateOfServer ||
      kCall == Call::kWrite) {
    Assume(!world.object.immutable && world.object.mount_refusal == 0);
  }
  Request request = AnyRequest();
  AttributeCaller caller = ToTheKernel(asker);
  // (A utimensat(2) by one who may not act as the owner is not sent.)
  if (kCall == Call::kTimes && SetsOneToNow(request)) caller.cap_fowner = true;
  // (Of a caller whose groups dcfs knows neither needs an assumption.)
  if (kCall == Call::kChown && kGroupsUnknown) {
    Assume(!KeepsSetgidByAnUnknownGroup(world.object, caller, request));
    Assume(!GivesToAnothersGroup(world.object, caller, request));
  }
  AttributeObject native = world.object;
  [[maybe_unused]] uint32_t before = native.mode;
  int64_t answer = Native(native, caller, request);

  // (Only passed on here. Which one it is: the proof of the request.)
  Storage<Mutation> mutation;
  absl::Status status = SetAttrFd(
      mutation.value, asker.credentials, fd, Sent(request, caller, writer),
      [&asker](uid_t owner, gid_t group) {
        Check(owner == world.object.owner && group == world.object.group,
              "asked-over-another");
        return asker.in_its_own;
      });

  int64_t of_dcfs = status.ok() ? 0 : -int64_t{CarriedErrno(status)};
  Check(of_dcfs == answer, "answer");
  CheckIsTheSame(world.object, native);
  Check(kCall == Call::kWrite || world.changes <= 1, "in-two-changes");
#ifdef VACUITY_ACCEPT
  Check(answer != 0, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  // The removal before a write is never refused here: that it takes a bit away.
  Check(kCall != Call::kWrite || native.mode == before, "vacuity-refuse");
  Check(answer == 0, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
