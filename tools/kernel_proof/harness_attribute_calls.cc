// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// The stand-ins for the calls that change attributes (attribute_calls.cc)
// against the kernel's own code of them (attribute_glue.c), for crux-llvm.
//
// Proved, for fchmodat2, fchownat, utimensat, truncate and ftruncate with any
// arguments, on an object of any type, mode, owner, size and times, for a
// caller of any file system ids and any of the capabilities that count:
// - the kernel answers just what the stand-in does;
// - the object has the mode, owner, size, times and capability xattr that the
//   stand-in leaves, whatever the answer;
// - the kernel sends a SIGXFSZ where the stand-in says so.
//
// Not covered:
// - a file system that does not change attributes by the kernel's common code,
//   as NFS, or that does more, as XFS, which clears set-id bits itself. The
//   glue has one that may refuse with any error, once setattr_prepare agreed;
// - what attribute_calls.h assumes;
// - a caller with more groups than its fsgid and one more;
// - the walk to a path;
// - what inode_permission answers: any answer is tried.

#include <sys/stat.h>

#include <array>
#include <cstdint>

#include "tools/kernel_proof/attribute_calls.h"
#include "tools/kernel_proof/attribute_glue.h"

// The calls crux-llvm gives a program (bedrock/proof/crucible.h has them
// too, which is not GPL code).
extern "C" {
void crucible_assume(uint8_t condition, const void *_Nonnull file, int line);
void crucible_assert(uint8_t condition, const void *_Nonnull what, int line);
int8_t crucible_int8_t(const void *_Nonnull name);
int32_t crucible_int32_t(const void *_Nonnull name);
int64_t crucible_int64_t(const void *_Nonnull name);
}

namespace dcfs {
namespace {

enum class Call : uint32_t { kChmod, kChown, kUtimens, kTruncate, kFtruncate };
constexpr Call kCall = Call::CALL;

// utimensat(2): the nanoseconds of a time are less than this.
constexpr int64_t kNanosecondsPerSecond = 1'000'000'000;

void Assume(bool condition) {
  crucible_assume(static_cast<uint8_t>(condition), __FILE__, 0);
}
void Check(bool condition, const void *_Nonnull what) {
  crucible_assert(static_cast<uint8_t>(condition), what, 0);
}
int32_t AnyBit(const void *_Nonnull name) { return crucible_int8_t(name) & 1; }
uint32_t Any32(const void *_Nonnull name) {
  return static_cast<uint32_t>(crucible_int32_t(name));
}

// An errno as a negative number, or 0.
int64_t AnyRefusal(const void *_Nonnull name) {
  // include/linux/err.h: MAX_ERRNO
  constexpr int64_t kMostErrno = 4095;
  int64_t refusal = crucible_int32_t(name);
  Assume(refusal <= 0 && refusal >= -kMostErrno);
  return refusal;
}

// Of an object or a clock. Its nanoseconds are less than a second.
KernelProofTime AnyTime(const void *_Nonnull name) {
  KernelProofTime time = {.seconds = crucible_int64_t(name),
                          .nanoseconds = crucible_int32_t(name)};
  Assume(time.nanoseconds >= 0 && time.nanoseconds < kNanosecondsPerSecond);
  return time;
}

uint32_t AnyMode() {
  uint32_t mode = Any32("mode");
  uint32_t type = mode & S_IFMT;
  Assume(mode <= (S_IFMT | ALLPERMS) &&
         (type == S_IFREG || type == S_IFDIR || type == S_IFLNK ||
          type == S_IFSOCK || type == S_IFIFO || type == S_IFCHR ||
          type == S_IFBLK));
  return mode;
}

// Of a user or group: -1 is none.
uint32_t AnyId(const void *_Nonnull name) {
  uint32_t id = Any32(name);
  Assume(id != ~uint32_t{0});
  return id;
}

int64_t AnySize(const void *_Nonnull name) {
  int64_t size = crucible_int64_t(name);
  Assume(size >= 0);
  return size;
}

KernelProofAttributes AnyAttributes() {
  KernelProofAttributes any = {
      .mode = AnyMode(),
      .owner = AnyId("owner"),
      .group = AnyId("group"),
      .size = AnySize("size"),
      .atime = AnyTime("atime"),
      .mtime = AnyTime("mtime"),
      .ctime = AnyTime("ctime"),
      .has_capability = AnyBit("has-capability"),
      .immutable = AnyBit("immutable"),
      .append_only = AnyBit("append-only"),
      .verity = AnyBit("verity"),
      .swap = AnyBit("swap"),
      .executed = AnyBit("executed"),
      .mount_refusal = AnyRefusal("mount-refusal"),
      .largest = AnySize("largest"),
      .earliest = crucible_int64_t("earliest"),
      .latest = crucible_int64_t("latest"),
      .whole_seconds = AnyBit("whole-seconds"),
      .fsuid = AnyId("fsuid"),
      .fsgid = AnyId("fsgid"),
      .other_group = AnyId("other-group"),
      .cap_chown = AnyBit("cap-chown"),
      .cap_fowner = AnyBit("cap-fowner"),
      .cap_fsetid = AnyBit("cap-fsetid"),
      .write_refusal = AnyRefusal("write-refusal"),
      .size_limit = static_cast<uint64_t>(crucible_int64_t("size-limit")),
      .size_signal = 0,
      .now = AnyTime("now"),
      .refusal = AnyRefusal("refusal"),
      .writable = AnyBit("writable")};
  Assume(any.earliest <= any.latest);
  return any;
}

AttributeTime TimeOf(const KernelProofTime &time) {
  return {.seconds = time.seconds, .nanoseconds = time.nanoseconds};
}

AttributeObject ObjectOf(const KernelProofAttributes &all) {
  return {.mode = all.mode,
          .owner = all.owner,
          .group = all.group,
          .size = all.size,
          .atime = TimeOf(all.atime),
          .mtime = TimeOf(all.mtime),
          .ctime = TimeOf(all.ctime),
          .has_capability = all.has_capability != 0,
          .immutable = all.immutable != 0,
          .append_only = all.append_only != 0,
          .verity = all.verity != 0,
          .swap = all.swap != 0,
          .executed = all.executed != 0,
          .mount_refusal = all.mount_refusal,
          .largest = all.largest,
          .earliest = all.earliest,
          .latest = all.latest,
          .whole_seconds = all.whole_seconds != 0};
}

AttributeCaller CallerOf(const KernelProofAttributes &all) {
  return {.fsuid = all.fsuid,
          .fsgid = all.fsgid,
          .other_group = all.other_group,
          .cap_chown = all.cap_chown != 0,
          .cap_fowner = all.cap_fowner != 0,
          .cap_fsetid = all.cap_fsetid != 0,
          .write_refusal = all.write_refusal,
          .size_limit = all.size_limit,
          .size_signal = false};
}

AttributeFate FateOf(const KernelProofAttributes &all) {
  return {.now = TimeOf(all.now),
          .refusal = all.refusal,
          .mount_first = kernel_proof_truncate_asks_the_mount_first() != 0};
}

// Any, of which a call takes what it has.
struct Arguments {
  uint32_t mode;
  uint32_t owner;
  uint32_t group;
  uint32_t flags;
  int64_t size;
  bool has_times;
  std::array<KernelProofTime, 2> times;
};

KernelProofTime AnyAskedTime(const void *_Nonnull name) {
  return {.seconds = crucible_int64_t(name),
          .nanoseconds = crucible_int64_t(name)};
}

Arguments AnyArguments() {
  return {.mode = Any32("new-mode"),
          .owner = Any32("new-owner"),
          .group = Any32("new-group"),
          .flags = Any32("flags"),
          .size = crucible_int64_t("new-size"),
          .has_times = AnyBit("has-times") != 0,
          .times = {AnyAskedTime("new-atime"), AnyAskedTime("new-mtime")}};
}

int64_t OfTheKernel(const Arguments &with) {
  switch (kCall) {
    case Call::kChmod:
      return kernel_proof_fchmodat2(with.mode, with.flags);
    case Call::kChown:
      return kernel_proof_fchownat(with.owner, with.group, with.flags);
    case Call::kUtimens:
      return with.has_times
                 ? kernel_proof_utimensat(with.times.data(), with.flags)
                 : kernel_proof_utimensat(nullptr, with.flags);
    case Call::kTruncate:
      return kernel_proof_truncate(with.size);
    case Call::kFtruncate:
      return kernel_proof_ftruncate(with.size);
  }
  __builtin_unreachable();
}

int64_t OfTheStandIn(AttributeObject &object, AttributeCaller &caller,
                     const Arguments &with, bool writable,
                     const AttributeFate &fate) {
  std::array<AttributeTime, 2> times = {TimeOf(with.times[0]),
                                        TimeOf(with.times[1])};
  switch (kCall) {
    case Call::kChmod:
      return KernelFchmodat2(object, caller, with.mode, with.flags, fate);
    case Call::kChown:
      return KernelFchownat(object, caller, with.owner, with.group, with.flags,
                            fate);
    case Call::kUtimens:
      return KernelUtimensat(object, caller, with.has_times ? &times : nullptr,
                             with.flags, fate);
    case Call::kTruncate:
      return KernelTruncate(object, caller, with.size, fate);
    case Call::kFtruncate:
      return KernelFtruncate(object, caller, writable, with.size, fate);
  }
  __builtin_unreachable();
}

void Prove() {
  KernelProofAttributes before = AnyAttributes();
  Arguments with = AnyArguments();
  kernel_proof_begin(&before);
  int64_t answer = OfTheKernel(with);
  KernelProofAttributes after = {};
  kernel_proof_read(&after);

  AttributeObject object = ObjectOf(before);
  AttributeCaller caller = CallerOf(before);
  int64_t told =
      OfTheStandIn(object, caller, with, before.writable != 0, FateOf(before));
  Check(answer == told, "answer");
  Check(after.mode == object.mode, "mode");
  Check(after.owner == object.owner, "owner");
  Check(after.group == object.group, "group");
  Check(after.size == object.size, "size");
  Check(TimeOf(after.atime) == object.atime, "atime");
  Check(TimeOf(after.mtime) == object.mtime, "mtime");
  Check(TimeOf(after.ctime) == object.ctime, "ctime");
  Check((after.has_capability != 0) == object.has_capability, "capability");
  Check((after.size_signal != 0) == caller.size_signal, "signal");
#ifdef VACUITY
  Check(answer != 0, "vacuity-done");
  Check(answer >= 0, "vacuity-refused");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
