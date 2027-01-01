// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A read and a write of a file on the backing filesystem (dcfs/backing.cc:
// ReadFile and WriteFile, as they are), for crux-llvm, over stand-ins for the
// kernel's calls that are proved against the kernel's own code
// (io_change_stubs.cc, tools/kernel_proof/io_calls.h).
//
// Proved, for a file of any size, append-only, written through, swap space or
// none of these, by a caller of any uid, and for anything that the filesystem
// refuses, or does with a part of the bytes:
// - a write of 1 byte to 1 MiB: what dcfs answers, how many bytes go to the
//   file, where, whether they are synced and how long the file is after, are
//   what they are where the program makes its pwrite(2) on the backing
//   filesystem itself, whether its descriptor has O_APPEND and whether dcfs's
//   has. The bytes are the request's;
// - a read of 1 to 3 bytes: dcfs answers as many bytes as the program gets from
//   its pread(2) of a filesystem that gives all that is there, or the same
//   errno.
//
// The kernel's FUSE side sends a write's place, which the harness takes to be
// the end of the file for a descriptor with O_APPEND, and the program's own
// else (mm/filemap.c:generic_write_checks, from fs/fuse/file.c). It has looked
// at the caller's RLIMIT_FSIZE.
//
// Not covered:
// - which bytes a read gives (//tools/parser_proof:call_read_file_proof_test
//   has it);
// - direct I/O, and a write of the kernel's page cache, which asks again for
//   what the file did not take (harness_write_file.cc);
// - a program's O_SYNC or O_DSYNC, for which the FUSE side sends its own FSYNC
//   after the write;
// - a write of more than one request, which natively is one;
// - a write at an offset above 2^62, or to the end of a file longer than that;
// - a descriptor without O_APPEND on a file that was made append-only after the
//   open;
// - a read that fails after it was given a part: a refusal is the same for
//   every call of dcfs's;
// - that the file changes between dcfs's calls, or that fstat(2) or the switch
//   to the caller fails;
// - what a write does to the times and takes of the mode
//   (harness_attribute_change.cc); and what io_calls.h says is not.

#include <fcntl.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "fusewire/init_choice.h"
#include "tools/kernel_proof/io_calls.h"
#include "tools/parser_proof/io_change_ghost.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_context.h"

namespace dcfs {
namespace {

// The run takes one of these (CALL).
enum class Call { kRead, kWrite };
constexpr Call kCall = CALL;

// The most a request holds: 1 MiB.
constexpr size_t kPage = 4096;
constexpr size_t kMostBytes = kMaxWritePages * kPage;
constexpr std::array<char, kMostBytes> kData = {};

int64_t AnyRefusal(const void *absl_nonnull name) {
  // include/linux/err.h:MAX_ERRNO
  constexpr int64_t kMostErrno = 4095;
  // include/linux/errno.h: EIOCBQUEUED, which io_calls.h rules out.
  constexpr int64_t kQueued = 529;
  auto refusal = static_cast<int32_t>(Any32(name));
  Assume(refusal <= 0 && refusal >= -kMostErrno && refusal != -kQueued);
  return refusal;
}

int64_t AnySize(const void *absl_nonnull name) {
  auto size = static_cast<int64_t>(Any64(name));
  Assume(size >= 0);
  return size;
}

IoFile AnyFile() {
  IoFile any = {.reads = kCall == Call::kRead,
                .writes = kCall == Call::kWrite,
                .status = Either("appends") ? uint32_t{O_APPEND} : 0,
                .size = AnySize("size"),
                .append_only = Either("append-only"),
                .written_through = Either("written-through"),
                .swap = Either("swap"),
                .most = AnySize("most")};
  Assume(any.size <= any.most);
  // Nobody opens such a file to write without it (open_calls.cc).
  Assume(kCall == Call::kRead || !any.append_only || any.status != 0);
  return any;
}

void CheckAnswer(const absl::StatusOr<size_t> &told, int64_t native) {
  int64_t of_dcfs = told.ok() ? static_cast<int64_t>(*told)
                              : -int64_t{CarriedErrno(told.status())};
  Check(of_dcfs == native, "answer");
}

int64_t ProveWrite(const FileDescriptor &fd) {
  AssertMayWaitForDisk();
  IoWorld &world = g_io_world;
  size_t size = Any64("count");
  Assume(size >= 1 && size <= kMostBytes);
  world.data = std::span(kData).first(size);
  // The program's own descriptor, on the same file.
  IoFile native = world.file;
  native.status = Either("program-appends") ? uint32_t{O_APPEND} : 0;
  Assume(!native.append_only || native.status != 0);
  int64_t offset = AnySize("offset");
  bool appends = native.status != 0;
  int64_t sent = appends ? native.size : offset;
  IoDone done = {};
  int64_t answer =
      KernelPwrite(native, kNoSizeLimit, size, offset, world.fate, done);
  // The program's own offset counts too, though O_APPEND moves it: one that is
  // out of range is refused by the FUSE side already (rw_verify_area).
  constexpr int64_t kFar = int64_t{1} << 62;
  Assume(offset <= kFar && sent <= kFar);

  // (Only passed on here. Which one it is: the proof of the request.)
  Storage<Mutation> mutation;
  CheckAnswer(
      WriteFile(
          mutation.value,
          {.uid = world.caller, .gid = 0, .groups = {}, .capabilities = {}}, fd,
          world.data, sent, FileIo::kBuffered),
      answer);
  Check(world.done.bytes == done.bytes, "bytes");
  if (done.bytes != 0) Check(world.done.place == done.place, "place");
  Check(world.done.synced == done.synced, "synced");
  Check(world.file.size == native.size, "size");
  return answer;
}

int64_t ProveRead(const FileDescriptor &fd) {
  AssertMayWaitForDisk();
  IoWorld &world = g_io_world;
  size_t size = Any64("count");
  Assume(size >= 1 && size <= kMostToRead);
  int64_t offset = AnySize("offset");
  IoDone done = {};
  IoFate all = {
      .refusal = world.fate.refusal, .taken = size, .sync_refusal = 0};
  int64_t answer = KernelPread(world.file, size, offset, all, done);

  absl::StatusOr<std::string> read =
      ReadFile(fd, size, offset, FileIo::kBuffered);
  if (read.ok()) {
    CheckAnswer(read->size(), answer);
  } else {
    CheckAnswer(read.status(), answer);
  }
  return answer;
}

void Prove() {
  FileDescriptor fd;
  g_io_world.given = &fd;
  g_io_world.file = AnyFile();
  g_io_world.fate = {.refusal = AnyRefusal("refusal"),
                     .taken = Any64("taken"),
                     .sync_refusal = AnyRefusal("sync-refusal")};
  g_io_world.caller = Any32("uid");
  [[maybe_unused]] int64_t answer =
      kCall == Call::kWrite ? ProveWrite(fd) : ProveRead(fd);
#ifdef VACUITY_ACCEPT
  Check(answer <= 0, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(answer >= 0, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
