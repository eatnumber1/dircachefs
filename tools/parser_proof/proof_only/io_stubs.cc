// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of functions that make system calls: each
// wrapper returns any answer its call may give, checks what it is asked for,
// and keeps what it did (io_ghost.h). They are linked over the wrappers in the
// bitcode only (bitcode.bzl).
//
// The kernel is not proved here: what the calls do is written by hand. An errno
// is any the kernel has, more than a call may give, so a proof covers what it
// may. The calls on a thread's credentials are credential_stubs.cc's, whose
// rules are proved against the kernel.

// include-cleaner attributes struct iovec to bits/types/struct_iovec.h.
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <sys/uio.h>  // RWF_NOAPPEND

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/proof/crucible.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

IoGhost g_io;

void Check(bool condition, const void *absl_nonnull what) {
  CrucibleAssert(static_cast<uint8_t>(condition), what, 0);
}
void Assume(bool condition) {
  CrucibleAssume(static_cast<uint8_t>(condition), __FILE__, 0);
}
bool Either(const void *absl_nonnull name) {
  return (CrucibleInt8(name) & 1) != 0;
}
uint32_t Any32(const void *absl_nonnull name) {
  return static_cast<uint32_t>(CrucibleInt64(name));
}
uint32_t Any32UpTo(const void *absl_nonnull name, uint32_t most) {
  uint32_t value = Any32(name);
  Assume(value <= most);
  return value;
}
uint64_t Any64(const void *absl_nonnull name) {
  return static_cast<uint64_t>(CrucibleInt64(name));
}

namespace {

constexpr int kMaxErrno = 4095;  // include/linux/err.h:MAX_ERRNO (Linux v6.18)

}  // namespace

absl::Status AnyErrno() {
  int error = static_cast<int>(Any32("errno"));
  Assume(error > 0 && error <= kMaxErrno);
  return ErrnoToStatus(error, "");
}
absl::Status AnyDatabaseError() {
  if (Either("database-errno")) {
    return ProducedErrnoToStatus(Either("no-memory") ? ENOMEM : EIO, "");
  }
  constexpr int kNotFound = static_cast<int>(absl::StatusCode::kNotFound);
  int code = static_cast<int>(Any32("database-code"));
  Assume(code > 0 && code != kNotFound &&
         code <= static_cast<int>(absl::StatusCode::kUnauthenticated));
  return {static_cast<absl::StatusCode>(code), ""};
}

namespace {

// Whether `bytes` are those of the request: `rest`, or the aligned copy of it.
bool AreTheRest(std::span<const char> bytes, std::span<const char> rest) {
  if (bytes.size() != rest.size()) return false;
  if (g_io.aligned.empty()) return bytes.data() == rest.data();
  int differ = 0;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < rest.size(); ++i) differ |= bytes[i] ^ rest[i];
  return bytes.data() == g_io.aligned.data() && differ == 0;
}

// The file takes `taken` of the bytes at `at`.
void Take(size_t taken, off_t at) {
  g_io.taken += taken;
  if (taken != 0) {
    g_io.file_size = std::max(g_io.file_size, at + static_cast<off_t>(taken));
  }
}

// A write of `bytes` at `at`: any count of them, an errno, or an errno and any
// count of them in the file. That is the sync's, of a file that is written
// through (chattr +S, a mount with `sync`; include/linux/fs.h:
// generic_write_sync, Linux v6.18). None is asked for after an error, but for
// the append that is owed.
absl::StatusOr<size_t> AnyWrite(std::span<const char> bytes, off_t at) {
  std::span<const char> rest = g_io.data.subspan(g_io.taken);
  Check(g_io.as_caller, "write-as-the-caller");
  Check(!g_io.no_more || g_io.writes < g_io.most_writes, "one-write");
  Check(AreTheRest(bytes, rest), "write-of-the-rest");
  Check(at == g_io.offset + static_cast<off_t>(g_io.taken), "write-place");
  Check(g_io.error == 0 || g_io.append_owed, "write-after-an-error");
  g_io.asked = true;
  g_io.append_owed = false;
  size_t taken = Any64("taken");
  Assume(taken <= bytes.size());
  if (Either("write")) {
    absl::Status failed = AnyErrno();
    g_io.error = StatusToErrno(failed);
    if (!Either("sync")) return failed;
    g_io.sync_failed = true;
    Take(taken, at);
    return failed;
  }
  Take(taken, at);
  // (Where all of them are asked for, a write of none can only be an error.)
  g_io.error = taken == 0 && !g_io.no_more ? EIO : 0;
  ++g_io.writes;
  Assume(g_io.writes <= g_io.most_writes);
  return taken;
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, as
// the symbols they override (the `__asm__` of each).
[[noreturn]] void Exit(int) __asm__("_ZN7bedrock8syscalls5_ExitEi");

// The end of the process: nothing of the run goes on. It ends only where the
// kernel refused the call before it (credential_stubs.cc).
void Exit(int) {
  Check(g_io.last_refused, "exit-without-a-refusal");
  Assume(false);
  __builtin_unreachable();
}

}  // namespace dcfs

namespace bedrock {

absl::StatusOr<size_t> BackingPwritev2(const FileDescriptor &,
                                       std::span<const struct iovec> iov,
                                       off_t offset, int flags) {
  dcfs::Check(iov.size() == 1 && flags == RWF_NOAPPEND, "write-flags");
  const struct iovec &all = iov.front();
  absl::StatusOr<size_t> written = dcfs::AnyWrite(
      SpanOf(static_cast<const char *>(all.iov_base), all.iov_len), offset);
  dcfs::g_io.append_owed =
      dcfs::g_io.error == EPERM && offset == dcfs::g_io.file_size;
  return written;
}

// The descriptor may be O_APPEND's, whose bytes go to the file's end.
absl::StatusOr<size_t> BackingPwrite(const FileDescriptor &,
                                     const void *absl_nonnull buf, size_t count,
                                     off_t offset) {
  dcfs::Check(offset == dcfs::g_io.file_size, "append-at-the-end");
  return dcfs::AnyWrite(SpanOf(static_cast<const char *>(buf), count), offset);
}

}  // namespace bedrock

namespace dcfs {

// absl::StatusOr<struct stat> as it lies in memory. The compiler reads the size
// before the status, and drops it where the status is an error: harmless on the
// machine, but crux refuses to read what nobody wrote, so an error has a size
// here too.
struct RawStat {
  uintptr_t status;
  struct stat value;
};

RawStat AnyStat(const FileDescriptor &) __asm__(
    "_ZN7bedrock12BackingFstatERKNS_14FileDescriptorE");
RawStat AnyStat(const FileDescriptor &) {
  RawStat raw = {.status = Inlined(0), .value = {}};
  raw.value.st_size = g_io.file_size;
  if (Either("fstat")) {
    // Nothing says now whether an append was owed.
    absl::Status failed = AnyErrno();
    g_io.append_owed = false;
    g_io.error = StatusToErrno(failed);
    raw.status = Inlined(failed);
  }
  return raw;
}

// LOG, for the line before the process ends (dcfs/as_caller.cc:
// ExitAfterFailedCredentialRestore): nothing is written, and the run goes on to
// the exit. (`void *` is absl's object for the
// message, whose header is absl's own.)
void LogStart(void *absl_nonnull, const void *absl_nonnull file, int line) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessageC1EPKciNS2_8ErrorTagE");
void LogStart(void *absl_nonnull, const void *absl_nonnull, int) {}
void LogLiteral(void *absl_nonnull, std::string_view text) __asm__(
    "_ZN4absl12lts_2026081712log_"
    "internal10LogMessage19CopyToEncodedBufferILNS2_"
    "10StringTypeE0EEEvNSt3__117basic_string_viewIcNS5_11char_traitsIcEEEE");
void LogLiteral(void *absl_nonnull, std::string_view) {}
void *absl_nonnull
LogStatus(void *absl_nonnull message, const void *absl_nonnull) __asm__(
    "_ZN4absl12lts_2026081712log_"
    "internal10LogMessagelsINS0_"
    "6StatusEEERS2_RKT_");
void *absl_nonnull LogStatus(void *absl_nonnull message,
                             const void *absl_nonnull) {
  return message;
}
void LogFlush(void *absl_nonnull) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessage5FlushEv");
void LogFlush(void *absl_nonnull) {}
void LogEnd(void *absl_nonnull) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessageD1Ev");
void LogEnd(void *absl_nonnull) {}
void LogFlushSinks() __asm__(
    "_ZN4absl12lts_2026081712log_internal13FlushLogSinksEv");
void LogFlushSinks() {}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
