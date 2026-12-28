// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// The stand-ins for fallocate and copy_file_range (space_calls.cc) against the
// kernel's own code of them (space_glue.c), for crux-llvm.
//
// Proved, for any mode, flags, places and lengths, descriptors opened in any
// way, files of any size, and whatever the file system answers:
// - the kernel answers just what the stand-in does;
// - fallocate asks the file system where the stand-in says so, once, for the
//   caller's own mode and range;
// - as many bytes are copied as the stand-in says, from where and to where it
//   says, and shared where it says so; the file is as long after;
// - the caller gets SIGXFSZ where the stand-in says so.
//
// Each place of the two files and each way to copy has its run.
//
// Not covered:
// - what space_calls.h assumes;
// - the copy by a read and a write (fs/splice.c:do_splice_direct), which the
//   glue has take any part of what it is asked for;
// - the places that copy_file_range hands back to its caller, and the times,
// the
//   set-id bits and the capability of the file after either call.

#include <cstdint>

#include "tools/kernel_proof/space_calls.h"
#include "tools/kernel_proof/space_glue.h"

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

enum class Call : uint32_t { kFallocate, kCopyFileRange };

constexpr Call kCall = Call::CALL;
constexpr CopyFrom kFrom = CopyFrom::FROM;
constexpr CopyWay kWay = CopyWay::WAY;
// Whether a file system that can share the blocks (CopyWay::kClone) does.
constexpr bool kShares = SHARES;
constexpr bool kAllocates = ALLOCATES;
constexpr bool kWritesZeroes = WRITES_ZEROES;

void Assume(bool condition) {
  crucible_assume(static_cast<uint8_t>(condition), __FILE__, 0);
}
void Check(bool condition, const void *_Nonnull what) {
  crucible_assert(static_cast<uint8_t>(condition), what, 0);
}
int32_t AnyBit(const void *_Nonnull name) { return crucible_int8_t(name) & 1; }

// An errno as a negative number, or 0.
int64_t AnyRefusal(const void *_Nonnull name) {
  // include/linux/err.h: MAX_ERRNO
  constexpr int64_t kMostErrno = 4095;
  int64_t refusal = crucible_int32_t(name);
  Assume(refusal <= 0 && refusal >= -kMostErrno);
  return refusal;
}

// A size, or the most that a size may be.
int64_t AnySize(const void *_Nonnull name) {
  int64_t size = crucible_int64_t(name);
  Assume(size >= 0);
  return size;
}

KernelProofSpaceFile AnyFile() {
  KernelProofSpaceFile any = {.reads = AnyBit("reads"),
                              .writes = AnyBit("writes"),
                              .appends = AnyBit("appends"),
                              .size = AnySize("size"),
                              .append_only = AnyBit("append-only"),
                              .immutable = AnyBit("immutable"),
                              .swap = AnyBit("swap"),
                              .most = AnySize("most")};
  // No file is longer than its file system allows.
  Assume(any.size <= any.most);
  return any;
}

KernelProofSpace AnySpace() {
  KernelProofSpace all = {
      .in = AnyFile(),
      .out = AnyFile(),
      .where = static_cast<uint32_t>(kFrom),
      .way = static_cast<uint32_t>(kWay),
      .allocates = kAllocates ? 1 : 0,
      .limit = static_cast<uint64_t>(crucible_int64_t("limit")),
      .refusal = AnyRefusal("refusal"),
      .taken = static_cast<uint64_t>(crucible_int64_t("taken")),
      .shared = crucible_int64_t("shared")};
  Assume((all.shared > 0) == kShares);
  if (kFrom == CopyFrom::kSameFile) {
    all.in.size = all.out.size;
    all.in.append_only = all.out.append_only;
    all.in.immutable = all.out.immutable;
    all.in.swap = all.out.swap;
  }
  if (kFrom == CopyFrom::kSameFile || kFrom == CopyFrom::kSameFileSystem) {
    all.in.most = all.out.most;
    Assume(all.in.size <= all.in.most);
  }
  return all;
}

SpaceFile FileOf(const KernelProofSpaceFile &file) {
  return {.reads = file.reads != 0,
          .writes = file.writes != 0,
          .appends = file.appends != 0,
          .size = file.size,
          .append_only = file.append_only != 0,
          .immutable = file.immutable != 0,
          .swap = file.swap != 0,
          .most = file.most};
}

int64_t ProveFallocate(const KernelProofSpace &before) {
  int32_t mode = crucible_int32_t("mode");
  int64_t offset = crucible_int64_t("offset");
  int64_t length = crucible_int64_t("length");
  int64_t answer = kernel_proof_fallocate(mode, offset, length);
  KernelProofSpaceDone after = {};
  kernel_proof_read(&after);

  bool asked = false;
  int64_t told = KernelFallocate(FileOf(before.out),
                                 {.allocates = kAllocates,
                                  .writes_zeroes = kWritesZeroes,
                                  .refusal = before.refusal},
                                 mode, offset, length, asked);
  Check(answer == told, "answer");
  Check(after.allocations == (asked ? 1 : 0), "asked");
  if (asked) {
    Check(after.of_the_files != 0, "of-the-files");
    Check(
        after.mode == mode && after.offset == offset && after.length == length,
        "asked-for");
  }
  return answer;
}

int64_t ProveCopy(const KernelProofSpace &before) {
  CopyRange range = {.from = crucible_int64_t("from"),
                     .to = crucible_int64_t("to"),
                     .count = static_cast<uint64_t>(crucible_int64_t("count")),
                     .flags = static_cast<uint32_t>(crucible_int32_t("flags"))};
  int64_t answer = kernel_proof_copy_file_range(range.from, range.to,
                                                range.count, range.flags);
  KernelProofSpaceDone after = {};
  kernel_proof_read(&after);

  SpaceFile out = FileOf(before.out);
  CopyDone done = {};
  int64_t told = KernelCopyFileRange(FileOf(before.in), out, kFrom, kWay,
                                     before.limit, range,
                                     {.refusal = before.refusal,
                                      .taken = before.taken,
                                      .shared = before.shared},
                                     done);
  Check(answer == told, "answer");
  Check(after.bytes == done.bytes, "bytes");
  if (done.bytes != 0) {
    Check(after.of_the_files != 0, "of-the-files");
    Check(after.from == done.from, "from");
    Check(after.to == done.to, "to");
  }
  Check((after.shared != 0) == done.shared, "shared");
  Check(after.size == out.size, "size");
  Check((after.signalled != 0) == done.signalled, "signalled");
  return answer;
}

void Prove() {
  KernelProofSpace before = AnySpace();
  kernel_proof_begin(&before);
  [[maybe_unused]] int64_t answer =
      kCall == Call::kFallocate ? ProveFallocate(before) : ProveCopy(before);
#ifdef VACUITY
  Check(answer <= 0, "vacuity-moved");
  Check(answer != 0, "vacuity-none");
  Check(answer >= 0, "vacuity-refused");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
