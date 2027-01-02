// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of a request on an open file's data (data_stubs.cc) keep for
// its harnesses: the file that is changed, as the backing filesystem has it and
// as the cache does; the descriptors; and the reply.
#ifndef TOOLS_PARSER_PROOF_DATA_GHOST_H_
#define TOOLS_PARSER_PROOF_DATA_GHOST_H_

#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "bedrock/fd.h"
#include "dcfs/kernel_cache.h"

namespace dcfs {

// Concrete: crux cannot follow ids that are not. The file a request is about
// (the one it changes), and the other of a copy, with their handles.
inline constexpr int64_t kDataFile = 7;
inline constexpr int64_t kOtherFile = 8;
inline constexpr uint64_t kDataHandle = 21;
inline constexpr uint64_t kOtherHandle = 22;

// The descriptors, by their numbers.
inline constexpr int kOtherFd = 1;    // the other file's
inline constexpr int kSharedFd = 2;   // the file's that all opens share
inline constexpr int kWriterFd = 3;   // BackingFile::write_fd
inline constexpr int kOldOwnFd = 4;   // OpenFile::own_fd, of an earlier request
inline constexpr int kOwnFd = 5;      // the one this request makes
inline constexpr int kPlainFd = 6;    // opened to write for this request alone
inline constexpr int kAppendFd = 7;   // the same, with O_APPEND
inline constexpr int kRemovedFd = 8;  // a removed record's
inline constexpr size_t kDataFds = 9;

struct DataFds {
  // The open ones, a bit for each.
  uint32_t open = 0;
  // Whether one to write was refused with EPERM, and one with O_APPEND then
  // not: of a file that was made append-only since its open.
  bool refused = false;
  bool append_only = false;
  // The number the next reopened one gets: 0, by its flags.
  int next = 0;
  // How often the request tried to open one to write.
  int reopens = 0;
};

// What the cache says of an xattr.
enum class CachedCapability : uint8_t { kUnknown, kAbsent, kPresent };

// The file's row: whether the cache takes its attributes for current, how many
// changes there had been when they were read, and what it has of
// security.capability.
struct DataRow {
  bool known = false;
  int read_at = 0;
  CachedCapability capability = CachedCapability::kUnknown;
};

struct DataGhost {
  // The slots of dcfs's tables, for the file and the other.
  void *absl_nullable file = nullptr;
  void *absl_nullable other_file = nullptr;
  void *absl_nullable open = nullptr;
  void *absl_nullable other_open = nullptr;

  // While the harness makes the state before: each call succeeds.
  bool all_succeed = false;
  DataFds fds;

  // The database: the row (none of a removed file), the mutation's phase 1 and
  // the transactions that are open, one in another.
  DataRow row;
  bool removed = false;
  bool marked = false;
  bool in_flight = false;
  bool owns = false;
  int transactions = 0;
  // A failed statement ended the whole transaction.
  bool ended = false;

  // The backing filesystem: how often the file changed, and whether it has a
  // capability.
  int changes = 0;
  bool capability = false;

  // The request: its caller, its bytes or its range, and its mode or flags.
  uid_t caller = 0;
  const void *absl_nullable data = nullptr;
  size_t size = 0;
  int64_t offset = 0;
  int64_t other_offset = 0;
  uint32_t flags = 0;
  // Whether a write is the kernel's writeback.
  bool writeback = false;
  // The errno that the first step before the call that failed did so with, or
  // 0.
  int refused = 0;
  // The call the request is for: asked, and what it answered, an errno or a
  // count.
  bool asked = false;
  int error = 0;
  size_t count = 0;
  // A copy: whether the filesystem ends one at a signal, and whether there is
  // more to copy and nothing that ends it.
  bool in_pieces = false;
  bool copy_goes_on = false;
  // After how many changes the kernel was last told to drop the attributes that
  // it keeps of the file (-1: never).
  int dropped_at = -1;

  // The fsync: how many changes it came after (-1: none was made), whether of
  // the data alone, the errno it answered, what was told of an earlier write,
  // and whether its failure is kept for the other opens.
  int synced_at = -1;
  bool synced_data_alone = false;
  int sync_error = 0;
  int told = 0;
  bool failure_kept = false;
  // What the open has been told of (OpenFile::write_errors_seen), and how often
  // it was asked whether there is more.
  uint64_t *absl_nullable seen = nullptr;
  int times_told = 0;
  // What it had been told of before the fsync, and the errno that it was owed
  // then, or 0; whether it was closed amid the fsync.
  uint64_t seen_before = 0;
  int owed = 0;
  bool closed_amid = false;

  // A read or a seek: whether it is at the end, the byte that is read, the
  // file's size, what the last seek was asked and answered, and whether the
  // size was asked for.
  bool at_end = false;
  char byte = 0;
  int64_t file_size = 0;
  int seeks = 0;
  int64_t sought = 0;
  int whence = 0;
  int64_t found = 0;
  bool sized = false;
  // Whether the file was given a hint to read ahead.
  bool hinted = false;

  // The cache's file: whether all that was committed is on the disk.
  bool cache_durable = false;
  int cache_error = 0;

  // The reply.
  int replies = 0;
  int reply_errno = 0;
  uint64_t reply_count = 0;
  bool replied_in_flight = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern DataGhost g_data __asm__("proof_data_ghost");
// The flags that each descriptor was opened with. By itself, since a number
// that crux does not know indexes it: in DataGhost each later store to that one
// would be compared with the place read, and the runs went from seconds to
// minutes.
extern std::array<int, kDataFds> g_fd_flags __asm__("proof_fd_flags");

bool IsOpen(int fd);
int NumberOf(const FileDescriptor &fd);
// A failure of a step before the call.
absl::Status Refusal();
// A reply was sent, with this errno, or 0, and count.
absl::Status CountReply(int error, uint64_t count);
// What is told to drop the attributes that the kernel keeps.
KernelCache &TheKernel();
// Whether what the cache says of the file is so.
void CheckTheRowIsTrue();
}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_DATA_GHOST_H_
