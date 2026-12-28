// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// The stand-ins for pread, pwrite and pwritev2 (io_calls.cc) against the
// kernel's own code of them (io_glue.c), for crux-llvm.
//
// Proved, for any count and offset, any of the four flags, a descriptor opened
// in any way, a file of any size, and whatever the file system does with the
// bytes:
// - the kernel answers just what the stand-in does;
// - as many bytes as the stand-in says went where it says, and they are the
//   caller's from the first on; the file is as long after as the stand-in says;
// - the bytes are synced where the stand-in says so, and with O_SYNC or
//   RWF_SYNC not the data alone;
// - the caller gets SIGXFSZ where the stand-in says so.
//
// Not covered:
// - what io_calls.h assumes;
// - the pages: that the file system has the bytes that it says it took. The
//   glue has a file system that takes any part of what it is asked for;
// - the times, the set-id bits and the capability of the file after a write
//   (attribute_calls.cc has what ftruncate(2) does to them).

#include <fcntl.h>
#include <linux/fs.h>

#include <cstdint>

#include "tools/kernel_proof/io_calls.h"
#include "tools/kernel_proof/io_glue.h"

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

enum class Call : uint32_t { kPread, kPwrite, kPwritev2 };

constexpr Call kCall = Call::CALL;
// Of pwritev2's flags, those that say whether the write goes to the file's end.
// Each choice of them has its run: the prover has no end on all at once.
constexpr uint32_t kEndFlags = END_FLAGS;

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
  // include/linux/errno.h: EIOCBQUEUED, which only a call that waits for
  // nothing may get (io_uring(7), aio(7)): the kernel stops at any other.
  constexpr int64_t kQueued = 529;
  int64_t refusal = crucible_int32_t(name);
  Assume(refusal <= 0 && refusal >= -kMostErrno && refusal != -kQueued);
  return refusal;
}

// A size, or the most that a size may be.
int64_t AnySize(const void *_Nonnull name) {
  int64_t size = crucible_int64_t(name);
  Assume(size >= 0);
  return size;
}

uint32_t AnyOf(const void *_Nonnull name, uint32_t bits) {
  auto any = static_cast<uint32_t>(crucible_int32_t(name));
  Assume((any & ~bits) == 0);
  return any;
}

KernelProofIo AnyIo() {
  KernelProofIo all = {
      .reads = AnyBit("reads"),
      .writes = AnyBit("writes"),
      .status = AnyOf("status", O_APPEND | O_SYNC),
      .size = AnySize("size"),
      .append_only = AnyBit("append-only"),
      .written_through = AnyBit("written-through"),
      .swap = AnyBit("swap"),
      .most = AnySize("most"),
      .limit = static_cast<uint64_t>(crucible_int64_t("limit")),
      .refusal = AnyRefusal("refusal"),
      .taken = static_cast<uint64_t>(crucible_int64_t("taken")),
      .sync_refusal = AnyRefusal("sync-refusal")};
  // No file is longer than its file system allows.
  Assume(all.size <= all.most);
  // The bit of O_SYNC that is its own comes with O_DSYNC: an open adds it
  // (open_calls.cc:FlagsOf).
  Assume((all.status & O_SYNC) == 0 || (all.status & O_DSYNC) != 0);
  return all;
}

// Of memory that a program has.
uint64_t AnyCount() {
  // The address space of a program on x86-64 (with 4 levels of page tables).
  constexpr uint64_t kMost = uint64_t{1} << 47;
  auto count = static_cast<uint64_t>(crucible_int64_t("count"));
  Assume(count <= kMost);
  return count;
}

struct Asked {
  uint64_t count;
  int64_t offset;
  uint32_t flags;
};

int64_t AskTheKernel(const Asked &asked) {
  switch (kCall) {
    case Call::kPread:
      return kernel_proof_pread(asked.count, asked.offset);
    case Call::kPwrite:
      return kernel_proof_pwrite(asked.count, asked.offset);
    case Call::kPwritev2:
      return kernel_proof_pwritev2(asked.count, asked.offset, asked.flags);
  }
}

int64_t AskTheStandIn(IoFile &file, uint64_t limit, const Asked &asked,
                      const IoFate &fate, IoDone &done) {
  switch (kCall) {
    case Call::kPread:
      return KernelPread(file, asked.count, asked.offset, fate, done);
    case Call::kPwrite:
      return KernelPwrite(file, limit, asked.count, asked.offset, fate, done);
    case Call::kPwritev2:
      return KernelPwritev2(file, limit, asked.count, asked.offset, asked.flags,
                            fate, done);
  }
}

void Prove() {
  KernelProofIo before = AnyIo();
  Asked asked = {.count = AnyCount(),
                 .offset = crucible_int64_t("offset"),
                 .flags = kEndFlags | AnyOf("flags", RWF_DSYNC | RWF_SYNC)};
  Assume(kCall != Call::kPwritev2 || asked.offset != -1);
  kernel_proof_begin(&before);
  int64_t answer = AskTheKernel(asked);
  KernelProofIoDone after = {};
  kernel_proof_read(&after);

  IoFile file = {.reads = before.reads != 0,
                 .writes = before.writes != 0,
                 .status = before.status,
                 .size = before.size,
                 .append_only = before.append_only != 0,
                 .written_through = before.written_through != 0,
                 .swap = before.swap != 0,
                 .most = before.most};
  IoDone done = {};
  int64_t told = AskTheStandIn(file, before.limit, asked,
                               {.refusal = before.refusal,
                                .taken = before.taken,
                                .sync_refusal = before.sync_refusal},
                               done);
  Check(answer == told, "answer");
  Check(after.bytes == done.bytes, "bytes");
  if (done.bytes != 0) {
    Check(after.place == done.place, "place");
    Check(after.of_the_caller != 0, "of-the-caller");
  }
  Check(after.size == file.size, "size");
  Check((after.synced != 0) == done.synced, "synced");
  bool of_all = (before.status & O_SYNC) == O_SYNC ||
                (kCall == Call::kPwritev2 && (asked.flags & RWF_SYNC) != 0);
  if (done.synced && of_all) Check(after.data_alone == 0, "synced-in-part");
  Check((after.signalled != 0) == done.signalled, "signalled");
#ifdef VACUITY
  Check(answer <= 0, "vacuity-moved");
  Check(answer >= 0, "vacuity-refused");
  Check(!done.synced, "vacuity-synced");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
