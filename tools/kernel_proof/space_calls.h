// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// Stand-ins for the kernel's fallocate(2) and copy_file_range(2) of regular
// files, for proofs about programs that call them. Each answers as the kernel
// answers its caller, an errno as a negative number, and says what the file
// system is asked for.
//
// harness_space_calls.cc proves over the kernel's own code that whatever the
// kernel answers and asks for is what the stand-in does. What these files may
// include: credential_calls.h.
//
// What they assume, and do not check:
// - each descriptor is one of a regular file, open (not with O_PATH), and has
//   O_LARGEFILE, as each has that a 64-bit program opened;
// - copy_file_range is given both places, in memory that is there;
// - what the file system does of its own: fallocate's space, zeros and size,
//   and its look at the caller's RLIMIT_FSIZE; which bytes a copy has, and that
//   the file is as long after it as they reach;
// - an error of the file system says that it copied no byte;
// - two files of one file system have one way to copy (CopyWay);
// - no security module and no fanotify(7) listener is asked;
// - nobody else changes the files meanwhile.

#ifndef DCFS_TOOLS_KERNEL_PROOF_SPACE_CALLS_H_
#define DCFS_TOOLS_KERNEL_PROOF_SPACE_CALLS_H_

#include <cstdint>

namespace dcfs {

// A descriptor and its file.
struct SpaceFile {
  bool reads;
  bool writes;
  // Whether the descriptor has O_APPEND.
  bool appends;
  // stat(2)'s
  int64_t size;
  // chattr(1)'s +a and +i
  bool append_only;
  bool immutable;
  // Whether it is swap space in use.
  bool swap;
  // The size that no file of its file system can pass.
  int64_t most;
};

// What the file system and the kernel's release can do.
struct Allocator {
  // Whether the file system has any fallocate(2).
  bool allocates;
  // Whether the release has FALLOC_FL_WRITE_ZEROES (6.17 on).
  bool writes_zeroes;
  // What the file system refuses with, a negative errno, or 0.
  int64_t refusal;
};

// `asked`: whether the file system is asked for it, with just the caller's mode
// and range.
int64_t KernelFallocate(const SpaceFile &file, const Allocator &by,
                        int32_t mode, int64_t offset, int64_t length,
                        bool &asked);

// Where the file that is copied from lies, as seen from the one copied to.
enum class CopyFrom : uint32_t {
  kSameFile,
  kSameFileSystem,
  // Another file system of the same type, and one of another type.
  kSameType,
  kAnotherType,
};

// How the file system of the file that is copied to copies.
enum class CopyWay : uint32_t {
  // It cannot: the kernel reads and writes (ext4).
  kReadAndWrite,
  // It shares the blocks if it can, else as above (btrfs, xfs).
  kClone,
  // It has a call for it (NFS, FUSE).
  kOwn,
};

struct CopyFate {
  // What the copy is refused with before it takes a byte: a negative errno, or
  // 0.
  int64_t refusal;
  // The bytes that it takes, if it is asked for as many.
  uint64_t taken;
  // What the file system shares of what it is asked for: bytes, 0 or an errno.
  int64_t shared;
};

struct CopyDone {
  // The bytes that are copied, from where to where.
  uint64_t bytes;
  int64_t from;
  int64_t to;
  // Whether they are shared.
  bool shared;
  // Whether the caller got SIGXFSZ.
  bool signalled;
};

struct CopyRange {
  int64_t from;
  int64_t to;
  uint64_t count;
  uint32_t flags;
};

// `limit`: getrlimit(2)'s of RLIMIT_FSIZE. For one file, `in` and `out` are its
// two descriptors, and `out` has its size after.
int64_t KernelCopyFileRange(const SpaceFile &in, SpaceFile &out, CopyFrom where,
                            CopyWay way, uint64_t limit, const CopyRange &range,
                            const CopyFate &fate, CopyDone &done);

}  // namespace dcfs

#endif  // DCFS_TOOLS_KERNEL_PROOF_SPACE_CALLS_H_
