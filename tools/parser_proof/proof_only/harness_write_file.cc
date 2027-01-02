// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The write of a request's data (dcfs/backing.cc:WriteFile, as it is), for
// crux-llvm, over the stubs of its system calls (io_stubs.cc) and of the switch
// to the caller (run_as_caller_stub.cc). Three proofs: a program's own write,
// the kernel's (WRITEBACK) and one past the page cache (DIRECT).
//
// Proved, for every length from one byte to kMostBytes (direct: for any one,
// two or kMostDirectBytes bytes), offset that keeps the end at or below 2^62
// and file size, and every answer of each call (an errno, any count, an errno
// and any count in the file, a refused switch):
// - each write is asked for as the caller, for exactly the bytes the file has
//   not taken, at their place; one that may append, only at the file's end;
// - OK says how many bytes the file has taken;
// - an error is that of the call that failed, with its errno, after which no
//   other call is made. An EPERM at the file's end is an append-only file's,
//   and the append is made first;
// - buffered and direct: bytes in the file are never told as an error, but for
//   the sync's own of a file that is written through (as natively);
// - writeback (the kernel's, which looks at no count): OK only if the file has
//   taken all of them, and EIO once it takes none;
// - direct: the bytes are written from a copy at the alignment.
//
// Not covered: that the bytes of a buffered write are the right ones other than
// by their address; direct writes of other lengths; std::align (align_stub.cc);
// the kernel, whose rules are io_stubs.cc's.

#include <sys/types.h>

#include <array>
#include <cstddef>
#include <span>

#include "absl/status/statusor.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "fusewire/init_choice.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_context.h"

namespace dcfs {
namespace {

#ifdef DIRECT
// chosen: more than one, so that their order counts.
constexpr size_t kMostDirectBytes = 3;
#else
// The most a request holds: 1 MiB.
constexpr size_t kPage = 4096;
constexpr size_t kMostBytes = kMaxWritePages * kPage;
constexpr std::array<char, kMostBytes> kData = {};
#endif

#ifdef WRITEBACK
constexpr FileIo kIo = FileIo::kWriteback;
// Any number of writes, by an induction made by hand, not by crux. Two writes
// show that the one after a short one asks for the rest of the bytes at their
// place, and WriteAllAt keeps nothing else from one write to the next. The rest
// and its place are themselves a request that this proof covers, so what holds
// of its first two writes holds of every two that follow each other.
constexpr int kMostWrites = 2;
#else
#ifdef DIRECT
constexpr FileIo kIo = FileIo::kDirect;
#else
constexpr FileIo kIo = FileIo::kBuffered;
#endif
// No other after the first that is no error.
constexpr int kMostWrites = 1;
#endif

void ProveWriteOf(std::span<const char> data) {
  AssertMayWaitForDisk();
  // chosen: far above any file's size, so that no sum with a length overflows.
  constexpr off_t kFar = off_t{1} << 62;
  size_t size = data.size();
  g_io.data = data;
  g_io.offset = static_cast<off_t>(Any64("offset"));
  Assume(g_io.offset >= 0 && g_io.offset <= kFar - static_cast<off_t>(size));
  g_io.file_size = static_cast<off_t>(Any64("file-size"));
  Assume(g_io.file_size >= 0);
  g_io.most_writes = kMostWrites;
  g_io.no_more = kIo != FileIo::kWriteback;
  Credentials caller = {.uid = 0, .gid = 0, .groups = {}, .capabilities = {}};
  g_io.caller = &caller;
  FileDescriptor fd;

  // (Only passed on here. Which one it is: the proof of the request.)
  Storage<Mutation> mutation;
  absl::StatusOr<size_t> answer =
      WriteFile(mutation.value, caller, fd, g_io.data, g_io.offset, kIo);

  if (kIo == FileIo::kWriteback) {
    if (answer.ok()) Check(g_io.taken == size, "lost-data");
  } else {
    Check(g_io.taken == 0 || answer.ok() || g_io.sync_failed,
          "taken-but-an-error");
  }
  if (answer.ok()) Check(*answer == g_io.taken, "answer-count");
  if (g_io.refused) Check(!answer.ok(), "answer-refused");
  Check(!g_io.append_owed, "no-append");
  Check(StatusToErrno(answer.status()) == g_io.error, "another-errno");
  Check(g_io.refused || g_io.asked, "no-write");
#ifdef VACUITY_ACCEPT
  if (answer.ok()) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (!answer.ok()) Check(false, "vacuity-refuse");
#endif
}

void Prove() {
#ifdef DIRECT
  std::array<char, kMostDirectBytes> data;
  for (char &byte : data) byte = static_cast<char>(Any32("byte"));
  // (Each a length that is written down: crux copies no symbolic one.)
  if (Either("one")) {
    ProveWriteOf(std::span(data).first<1>());
  } else if (Either("two")) {
    ProveWriteOf(std::span(data).first<2>());
  } else {
    ProveWriteOf(data);
  }
#else
  size_t size = Any64("size");
  Assume(size >= 1 && size <= kMostBytes);
  ProveWriteOf(std::span(kData).first(size));
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
