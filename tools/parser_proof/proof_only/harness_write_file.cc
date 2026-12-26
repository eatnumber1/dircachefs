// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The write of a request's data (dcfs/backing.cc:WriteFile, as it is), for
// crux-llvm, over the stubs of its system calls (io_stubs.cc) and of the switch
// to the caller (run_as_caller_stub.cc). Two proofs, by WRITEBACK.
//
// Proved, for every length from one byte to kMostBytes, offset that keeps the
// end at or below 2^62, file size and caller's uid, and every answer of each
// call (an errno, any count, a refused switch):
// - each write is asked for as the caller, for exactly the bytes the file has
//   not taken, at their place; one that may append, only at the file's end;
// - OK says how many bytes the file has taken; a refused switch is an error;
// - buffered (a program's own write): bytes in the file are never told as an
//   error;
// - writeback (the kernel's, which looks at no count): OK only if the file has
//   taken all of them.
//
// Not covered: that the writes end where one takes no bytes, again and again (a
// run is not looked at past kMostWrites; dcfs/write_file_test.cc has that
// case); direct I/O; an error of a write whose bytes the file has taken (a
// file that is written through, io_stubs.cc: buffered, it is told as an error,
// as natively); that the bytes are the right ones other than by their address;
// the caller's gid, groups, umask and capabilities; the kernel, whose rules
// are io_stubs.cc's.

#include <sys/types.h>

#include <array>
#include <cstddef>
#include <span>

#include "absl/status/statusor.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "dcfs/backing.h"
#include "fusewire/fuse_init_policy.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

// The most a request holds: 1 MiB.
constexpr size_t kPage = 4096;
constexpr size_t kMostBytes = kMaxWritePages * kPage;
constexpr std::array<char, kMostBytes> kData = {};

#ifdef WRITEBACK
constexpr FileIo kIo = FileIo::kWriteback;
// Any number of writes, by an induction made by hand, not by crux. Two writes
// show that the one after a short one asks for the rest of the bytes at their
// place, and WriteAllAt keeps nothing else from one write to the next. The rest
// and its place are themselves a request that this proof covers, so what holds
// of its first two writes holds of every two that follow each other.
constexpr int kMostWrites = 2;
#else
constexpr FileIo kIo = FileIo::kBuffered;
// No other after the first that is no error.
constexpr int kMostWrites = 1;
#endif

void Prove() {
  // chosen: far above any file's size, so that no sum with a length overflows.
  constexpr off_t kFar = off_t{1} << 62;
  size_t size = Any64("size");
  Assume(size >= 1 && size <= kMostBytes);
  g_io.data = std::span(kData).first(size);
  g_io.offset = static_cast<off_t>(Any64("offset"));
  Assume(g_io.offset >= 0 && g_io.offset <= kFar - static_cast<off_t>(size));
  g_io.file_size = static_cast<off_t>(Any64("file-size"));
  Assume(g_io.file_size >= 0);
  g_io.caller = Any32("uid");
  g_io.most_writes = kMostWrites;
  g_io.no_more = kIo == FileIo::kBuffered;
  Credentials caller = {
      .uid = g_io.caller, .gid = 0, .groups = {}, .capabilities = {}};
  FileDescriptor fd;

  absl::StatusOr<size_t> answer =
      WriteFile(caller, fd, g_io.data, g_io.offset, kIo);

  if (kIo == FileIo::kWriteback) {
    if (answer.ok()) Check(g_io.taken == size, "lost-data");
  } else {
    if (g_io.taken != 0) Check(answer.ok(), "taken-but-an-error");
  }
  if (answer.ok()) Check(*answer == g_io.taken, "answer-count");
  if (g_io.refused) Check(!answer.ok(), "answer-refused");
  Check(g_io.refused || g_io.asked, "no-write");
#ifdef VACUITY_ACCEPT
  if (answer.ok()) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (!answer.ok()) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
