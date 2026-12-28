// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// The stand-in for openat (open_calls.cc) against the kernel's own code of it
// (open_glue.c), for crux-llvm.
//
// Proved, for any flags without O_CREAT, O_TMPFILE and O_EMPTYPATH, on an
// object of any type, mode, owner and group, for a caller of any file system
// ids and any of the capabilities that count:
// - the kernel answers just what the stand-in does;
// - a descriptor is there where the answer is one, and else none, and its
//   F_GETFL, its F_GETFD and whether it reads and writes are the stand-in's;
// - the object is truncated where the stand-in says so, and its count of
//   writers is right, also once an open failed after it was counted.
//
// Not covered:
// - what open_calls.h assumes: of the path, ids that are not mapped, a file
//   system with rights of its own or ACLs, listeners, leases and full tables;
// - what the truncation of O_TRUNC does (attribute_calls.cc has truncate(2)):
//   it is the glue's, which may refuse with any error;
// - which descriptor is the lowest that is free: 0, the first of a new table;
// - a caller with more groups than its fsgid and one more.

#include <fcntl.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstdint>

#include "tools/kernel_proof/open_calls.h"
#include "tools/kernel_proof/open_glue.h"

// The calls crux-llvm gives a program (bedrock/proof/crucible.h has them
// too, which is not GPL code).
extern "C" {
void crucible_assume(uint8_t condition, const void *_Nonnull file, int line);
void crucible_assert(uint8_t condition, const void *_Nonnull what, int line);
int8_t crucible_int8_t(const void *_Nonnull name);
int32_t crucible_int32_t(const void *_Nonnull name);
}

namespace dcfs {
namespace {

// Whether the caller may have no descriptor more. The prover is slow on a table
// of descriptors that it knows only by a condition, so each has its run.
constexpr bool kNoDescriptor = NO_DESCRIPTOR;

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

uint32_t AnyFlags(uint32_t mode) {
  // include/uapi/asm-generic/fcntl.h: __O_TMPFILE
  constexpr uint32_t kTemporary = 020000000;
  // include/uapi/asm-generic/fcntl.h: O_EMPTYPATH, from 7.0 on
  constexpr uint32_t kEmptyPath = 1U << 26;
  uint32_t flags = Any32("flags");
  Assume((flags & (O_CREAT | kTemporary | kEmptyPath)) == 0);
  Assume((mode & S_IFMT) != S_IFLNK || (flags & O_NOFOLLOW) != 0);
  return flags;
}

int32_t AnyWriters() {
  // Far more than the machine has files.
  constexpr int32_t kMost = 1 << 30;
  int32_t writers = crucible_int32_t("writers");
  Assume(writers >= -kMost && writers <= kMost);
  return writers;
}

KernelProofOpen AnyOpen() {
  return {.mode = AnyMode(),
          .owner = AnyId("owner"),
          .group = AnyId("group"),
          .immutable = AnyBit("immutable"),
          .append_only = AnyBit("append-only"),
          .writers = AnyWriters(),
          .read_only = AnyBit("read-only"),
          .mount_refusal = AnyRefusal("mount-refusal"),
          .no_devices = AnyBit("no-devices"),
          .fsuid = AnyId("fsuid"),
          .fsgid = AnyId("fsgid"),
          .other_group = AnyId("other-group"),
          .cap_dac_override = AnyBit("cap-dac-override"),
          .cap_dac_read_search = AnyBit("cap-dac-read-search"),
          .cap_fowner = AnyBit("cap-fowner"),
          .no_descriptor = kNoDescriptor ? 1 : 0,
          .refusal = AnyRefusal("refusal"),
          .direct = AnyBit("direct"),
          .truncate_refusal = AnyRefusal("truncate-refusal")};
}

OpenObject ObjectOf(const KernelProofOpen &all) {
  return {.mode = all.mode,
          .owner = all.owner,
          .group = all.group,
          .immutable = all.immutable != 0,
          .append_only = all.append_only != 0,
          .writers = all.writers,
          .read_only = all.read_only != 0,
          .mount_refusal = all.mount_refusal,
          .no_devices = all.no_devices != 0};
}

OpenCaller CallerOf(const KernelProofOpen &all) {
  return {.fsuid = all.fsuid,
          .fsgid = all.fsgid,
          .other_group = all.other_group,
          .cap_dac_override = all.cap_dac_override != 0,
          .cap_dac_read_search = all.cap_dac_read_search != 0,
          .cap_fowner = all.cap_fowner != 0,
          .descriptor = all.no_descriptor != 0 ? -EMFILE : 0};
}

void Prove() {
  KernelProofOpen before = AnyOpen();
  uint32_t flags = AnyFlags(before.mode);
  kernel_proof_begin(&before);
  int64_t answer = kernel_proof_openat(flags, Any32("new-mode"));
  KernelProofOpened after = {};
  kernel_proof_read(&after);

  OpenObject object = ObjectOf(before);
  OpenedFile file = {};
  bool truncated = false;
  int64_t told = KernelOpenat(object, CallerOf(before), flags,
                              {.refusal = before.refusal,
                               .direct = before.direct != 0,
                               .truncate_refusal = before.truncate_refusal},
                              file, truncated);
  Check(answer == told, "answer");
  Check((after.open != 0) == (told >= 0), "open");
  Check(after.status == file.status, "status");
  Check((after.close_on_exec != 0) == file.close_on_exec, "close-on-exec");
  Check((after.reads != 0) == file.reads, "reads");
  Check((after.writes != 0) == file.writes, "writes");
  Check((after.truncated != 0) == truncated, "truncated");
  Check(after.writers == object.writers, "writers");
#ifdef VACUITY
  Check(answer < 0, "vacuity-opened");
  Check(answer >= 0, "vacuity-refused");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
