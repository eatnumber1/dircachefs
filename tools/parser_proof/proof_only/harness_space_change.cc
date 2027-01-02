// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An fallocate and a copy_file_range of a file on the backing filesystem
// (dcfs/backing.cc: FallocateFd and CopyFileRangeFd, as they are), for
// crux-llvm, over stand-ins for the kernel's calls that are proved against the
// kernel's own code (space_change_stubs.cc, tools/kernel_proof/space_calls.h).
//
// The program's call goes to the kernel's code of a file on FUSE, which is that
// of any file system: the same stand-in, of a file without the backing one's
// flags, of any size, on a file system with a copy of its own. What it lets
// through goes to dcfs, on dcfs's own descriptors. Beside it, the program makes
// the same call on the backing filesystem itself. Proved, for files of any
// size, a caller of any uid, for a copy with any RLIMIT_FSIZE, and whatever the
// filesystem answers but the errnos below:
// - an fallocate answers the same, and asks the filesystem for the same mode
//   and range, or both ask for nothing. The file can be append-only, immutable
//   or swap space;
// - a copy answers the same, takes the same bytes from and to the same places,
//   shares them where the native one does, leaves the file as long, and sends
//   the program SIGXFSZ where the native one does.
//
// Not covered:
// - an fallocate that the kernel's FUSE side refuses with EOPNOTSUPP
//   (fs/fuse/file.c:fuse_file_fallocate): any but the plain one, a hole and a
//   range of zeros;
// - an fallocate past the program's RLIMIT_FSIZE. The FUSE side looks at it
//   first: of an append-only or immutable file, and on a filesystem without
//   fallocate, the program gets EFBIG and SIGXFSZ where the native call gives
//   EPERM or EOPNOTSUPP;
// - a filesystem that answers ENOSYS, which the FUSE side takes for EOPNOTSUPP
//   and never asks again, or an errno of 512 or more, which it takes no reply
//   with (fs/fuse/dev.c);
// - the FUSE side's own code (fs/fuse/file.c), which is read here and not
//   proved. What it writes back before it asks dcfs can fail;
// - a copy between dcfs and another filesystem;
// - a range past the last offset there is, of a file that takes no such change:
//   the FUSE side knows no flags of the file, and says EFBIG first;
// - a copy from or to a file that is swap space, or to one that is immutable.
//   dcfs refuses it too, but the FUSE side looks at the range before;
// - a copy that would pass the largest size a file can have, or of 4 GiB or
//   more, of which FUSE asks for less;
// - a copy that the filesystem refuses with EOPNOTSUPP or EXDEV: the kernel
//   then reads and writes the file through FUSE (harness_io_change.cc);
// - that a file changes between the calls, or that the switch to the caller
//   fails;
// - what either call does to the times and takes of the mode
//   (harness_attribute_change.cc); and what space_calls.h says is not.

#include <linux/falloc.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "tools/kernel_proof/space_calls.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/space_change_ghost.h"
#include "tools/parser_proof/xattr_context.h"

namespace dcfs {
namespace {

// The run takes one of each of these.
enum class Call { kFallocate, kCopy };
constexpr Call kCall = CALL;
constexpr CopyFrom kFrom = CopyFrom::FROM;
constexpr CopyWay kWay = CopyWay::WAY;

int64_t AnyRefusal(const void *absl_nonnull name) {
  // fs/fuse/dev.c:fuse_dev_do_write takes no reply with a larger one.
  constexpr int64_t kMostErrno = 511;
  auto refusal = static_cast<int32_t>(Any32(name));
  Assume(refusal <= 0 && refusal >= -kMostErrno && refusal != -ENOSYS);
  return refusal;
}

int64_t AnySize(const void *absl_nonnull name) {
  auto size = static_cast<int64_t>(Any64(name));
  Assume(size >= 0);
  return size;
}

// A program's descriptor of a file, on the backing filesystem.
SpaceFile AnyFile() {
  SpaceFile any = {.reads = Either("reads"),
                   .writes = Either("writes"),
                   .appends = Either("appends"),
                   .size = AnySize("size"),
                   .append_only = Either("append-only"),
                   .immutable = Either("immutable"),
                   .swap = Either("swap"),
                   .most = AnySize("most")};
  Assume(any.size <= any.most);
  return any;
}

// The program's descriptor of `file` on dcfs.
SpaceFile OnFuse(const SpaceFile &file) {
  SpaceFile seen = file;
  seen.append_only = false;
  seen.immutable = false;
  seen.swap = false;
  // fs/fuse/inode.c: s_maxbytes is MAX_LFS_FILESIZE.
  seen.most = std::numeric_limits<int64_t>::max();
  return seen;
}

// dcfs's descriptor of `file`: open to read and write, whatever the program's
// is.
SpaceFile OfDcfs(const SpaceFile &file, bool appends) {
  SpaceFile own = file;
  own.reads = true;
  own.writes = true;
  own.appends = appends;
  return own;
}

int64_t AnswerOf(const absl::Status &status) {
  return -int64_t{CarriedErrno(status)};
}

int64_t ProveFallocate(const FileDescriptor &fd) {
  AssertMayWaitForDisk();
  SpaceWorld &world = g_space_world;
  SpaceFile native = AnyFile();
  auto mode = static_cast<int32_t>(Any32("mode"));
  auto offset = static_cast<int64_t>(Any64("offset"));
  auto length = static_cast<int64_t>(Any64("length"));
  constexpr int32_t kServed =
      FALLOC_FL_KEEP_SIZE | FALLOC_FL_PUNCH_HOLE | FALLOC_FL_ZERO_RANGE;
  Assume((mode & ~kServed) == 0);
  bool passes_the_last = offset >= 0 && length > 0 &&
                         offset > std::numeric_limits<int64_t>::max() - length;
  Assume(!passes_the_last ||
         !(native.append_only || native.immutable || native.swap));
  world.out = OfDcfs(native, Either("dcfs-appends"));
  world.allocator = {.allocates = Either("allocates"),
                     .writes_zeroes = Either("writes-zeroes"),
                     .refusal = AnyRefusal("refusal")};
  bool asked = false;
  int64_t answer =
      KernelFallocate(native, world.allocator, mode, offset, length, asked);

  bool sent = false;
  int64_t told = KernelFallocate(
      OnFuse(native), {.allocates = true, .writes_zeroes = true, .refusal = 0},
      mode, offset, length, sent);
  if (sent) {
    // (Only passed on here. Which one it is: the proof of the request.)
    Storage<Mutation> mutation;
    told = AnswerOf(FallocateFd(
        mutation.value,
        {.uid = world.caller, .gid = 0, .groups = {}, .capabilities = {}}, fd,
        mode, offset, length));
  }
  Check(told == answer, "answer");
  Check(world.allocated == asked, "asked");
  if (asked) {
    Check(
        world.mode == mode && world.offset == offset && world.length == length,
        "asked-for");
  }
  return answer;
}

void CheckCopied(const CopyDone &through, const CopyDone &native) {
  Check(through.bytes == native.bytes, "bytes");
  if (native.bytes == 0) return;
  Check(through.from == native.from, "from");
  Check(through.to == native.to, "to");
  Check(through.shared == native.shared, "shared");
}

int64_t ProveCopy(const FileDescriptor &from, const FileDescriptor &to) {
  AssertMayWaitForDisk();
  // fs/fuse/file.c:__fuse_copy_file_range, whole pages below 4 GiB.
  constexpr uint64_t kMostSent = 0xfffff000;
  SpaceWorld &world = g_space_world;
  SpaceFile in = AnyFile();
  SpaceFile out = AnyFile();
  in.most = out.most;
  Assume(in.size <= in.most);
  if (kFrom == CopyFrom::kSameFile) in.size = out.size;
  Assume(!in.swap && !out.swap && !out.immutable);
  CopyRange range = {.from = static_cast<int64_t>(Any64("from")),
                     .to = static_cast<int64_t>(Any64("to")),
                     .count = Any64("count"),
                     .flags = Any32("flags")};
  Assume(range.count <= kMostSent);
  Assume(range.to < 0 ||
         range.to <= out.most - static_cast<int64_t>(range.count));
  uint64_t limit = Any64("limit");
  world.in = OfDcfs(in, Either("dcfs-appends"));
  // (No copy may go to a descriptor with O_APPEND: CopyFileRange opens
  // another.)
  world.out = OfDcfs(out, /*appends=*/false);
  world.where = kFrom;
  world.way = kWay;
  world.fate = {.refusal = AnyRefusal("refusal"),
                .taken = Any64("taken"),
                .shared = static_cast<int64_t>(Any64("shared"))};
  Assume(world.fate.refusal != -EOPNOTSUPP && world.fate.refusal != -EXDEV);
  SpaceFile seen_in = OnFuse(in);
  SpaceFile seen = OnFuse(out);
  CopyDone done = {};
  int64_t answer =
      KernelCopyFileRange(in, out, kFrom, kWay, limit, range, world.fate, done);

  // What it lets through, all of which a file system of its own would take.
  CopyDone sent = {};
  int64_t told = KernelCopyFileRange(
      seen_in, seen, kFrom, CopyWay::kOwn, limit, range,
      {.refusal = 0, .taken = ~uint64_t{0}, .shared = 0}, sent);
  if (sent.bytes != 0) {
    // (Only passed on here. Which one it is: the proof of the request.)
    Storage<Mutation> mutation;
    absl::StatusOr<size_t> copied = CopyFileRangeFd(
        mutation.value,
        {.uid = world.caller, .gid = 0, .groups = {}, .capabilities = {}}, from,
        sent.from, to, sent.to, sent.bytes, /*flags=*/0);
    told =
        copied.ok() ? static_cast<int64_t>(*copied) : AnswerOf(copied.status());
  }
  Check(told == answer, "answer");
  CheckCopied(world.done, done);
  Check(world.out.size == out.size, "size");
  Check(sent.signalled == done.signalled && !world.done.signalled, "signalled");
  return answer;
}

void Prove() {
  FileDescriptor from;
  FileDescriptor to;
  g_space_world.from = &from;
  g_space_world.to = &to;
  g_space_world.caller = Any32("uid");
  [[maybe_unused]] int64_t answer =
      kCall == Call::kFallocate ? ProveFallocate(to) : ProveCopy(from, to);
#ifdef VACUITY_ACCEPT
  Check(answer < (kCall == Call::kFallocate ? 0 : 1), "vacuity-accept");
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
