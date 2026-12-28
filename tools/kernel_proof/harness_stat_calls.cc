// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// The stand-in for statx (stat_calls.cc) against the kernel's own code of it
// (stat_glue.c), for crux-llvm.
//
// Proved, for statx with any flags and mask, by a path and by a descriptor, of
// an object of any type and with any attributes, on any mount:
// - the kernel answers just what the stand-in does;
// - each byte of the caller's struct statx is what the stand-in puts there, and
//   as it was where the answer is an errno.
//
// Not covered:
// - a file system that does not have the kernel fill in what is in memory. The
//   glue has one that may refuse with any error, and adds any birth time, mask
//   and attributes. It tells no alignments, no subvolume and no atomic writes;
// - what stat_calls.h assumes;
// - an object with STATX_ATTR_DAX that the kernel, not its file system, sets:
//   LKL has no such memory;
// - the walk to a path.

#include <fcntl.h>
#include <linux/stat.h>
#include <sys/stat.h>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>

#include "tools/kernel_proof/stat_calls.h"
#include "tools/kernel_proof/stat_glue.h"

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

// How the object is named.
enum class By : uint32_t { kPath, kDescriptor };
constexpr By kBy = By::BY;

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
uint64_t Any64(const void *_Nonnull name) {
  return static_cast<uint64_t>(crucible_int64_t(name));
}

// An errno as a negative number, or 0.
int64_t AnyRefusal(const void *_Nonnull name) {
  // include/linux/err.h: MAX_ERRNO
  constexpr int64_t kMostErrno = 4095;
  int64_t refusal = crucible_int32_t(name);
  Assume(refusal <= 0 && refusal >= -kMostErrno);
  return refusal;
}

KernelProofTime AnyTime(const void *_Nonnull name) {
  // utimensat(2): the nanoseconds of a time are less than this.
  constexpr uint32_t kNanosecondsPerSecond = 1'000'000'000;
  KernelProofTime time = {.seconds = crucible_int64_t(name),
                          .nanoseconds = Any32(name)};
  Assume(time.nanoseconds < kNanosecondsPerSecond);
  return time;
}

// Of a user or group: -1 is none.
uint32_t AnyId(const void *_Nonnull name) {
  uint32_t id = Any32(name);
  Assume(id != ~uint32_t{0});
  return id;
}

KernelProofStat AnyStat() {
  KernelProofStat any = {.mode = Any32("mode"),
                         .links = Any32("links"),
                         .owner = AnyId("owner"),
                         .group = AnyId("group"),
                         .number = Any64("number"),
                         .size = Any64("size"),
                         .blocks = Any64("blocks"),
                         .block_size = Any32("block-size"),
                         .atime = AnyTime("atime"),
                         .btime = AnyTime("btime"),
                         .ctime = AnyTime("ctime"),
                         .mtime = AnyTime("mtime"),
                         .device = Any32("device"),
                         .rdev = Any32("rdev"),
                         .automount = AnyBit("automount"),
                         .verity = AnyBit("verity"),
                         .without_atime = AnyBit("without-atime"),
                         .told = Any32("told"),
                         .attributes = Any64("attributes"),
                         .known_attributes = Any64("known-attributes"),
                         .mount_number = Any32("mount-number"),
                         .unique_mount_number = Any64("unique-mount-number"),
                         .is_mount_root = AnyBit("is-mount-root"),
                         .refusal = AnyRefusal("refusal")};
  // The kernel counts its mounts in an int.
  Assume(any.mode <= (S_IFMT | ALLPERMS) &&
         static_cast<int32_t>(any.mount_number) >= 0);
  return any;
}

StatTime TimeOf(const KernelProofTime &time) {
  return {.seconds = time.seconds, .nanoseconds = time.nanoseconds};
}

StatObject ObjectOf(const KernelProofStat &all) {
  return {.mode = all.mode,
          .links = all.links,
          .owner = all.owner,
          .group = all.group,
          .number = all.number,
          .size = all.size,
          .blocks = all.blocks,
          .block_size = all.block_size,
          .atime = TimeOf(all.atime),
          .btime = TimeOf(all.btime),
          .ctime = TimeOf(all.ctime),
          .mtime = TimeOf(all.mtime),
          .device_major = kernel_proof_major(all.device),
          .device_minor = kernel_proof_minor(all.device),
          .rdev_major = kernel_proof_major(all.rdev),
          .rdev_minor = kernel_proof_minor(all.rdev),
          .automount = all.automount != 0,
          .verity = all.verity != 0,
          .without_atime = all.without_atime != 0,
          .told = all.told,
          .attributes = all.attributes,
          .known_attributes = all.known_attributes,
          .mount_number = all.mount_number,
          .unique_mount_number = all.unique_mount_number,
          .is_mount_root = all.is_mount_root != 0};
}

using Words = std::array<uint64_t, sizeof(struct statx) / sizeof(uint64_t)>;

int64_t OfTheKernel(uint32_t flags, uint32_t mask, Words &to) {
  if (kBy == By::kPath) {
    return kernel_proof_statx("n", flags, mask, to.data());
  }
  Assume((flags & AT_EMPTY_PATH) != 0);
  return kernel_proof_statx("", flags, mask, to.data());
}

void Prove() {
  KernelProofStat all = AnyStat();
  uint32_t flags = Any32("flags");
  uint32_t mask = Any32("mask");
  Words of_the_kernel = {};
  for (uint64_t &word : of_the_kernel) word = Any64("buffer");
  auto of_the_stand_in = std::bit_cast<struct statx>(of_the_kernel);

  kernel_proof_begin(&all);
  int64_t answer = OfTheKernel(flags, mask, of_the_kernel);
  Check(answer == KernelStatx(ObjectOf(all), flags, mask, of_the_stand_in,
                              all.refusal),
        "answer");
  auto words = std::bit_cast<Words>(of_the_stand_in);
  for (size_t at = 0; at < words.size(); at++) {
    Check(of_the_kernel[at] == words[at], "told");
  }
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
