// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of functions that make system calls: each
// wrapper returns any answer its call may give, checks what it is asked for,
// and keeps what it did (io_ghost.h). They are linked over the wrappers in the
// bitcode only (bitcode.bzl).
//
// The kernel is not proved: what the calls do is written here by hand, each
// rule beside the kernel facts case that pins it. An errno is any the kernel
// has, more than a call may give, so a proof covers what it may.
//
// include-cleaner attributes struct iovec to bits/types/struct_iovec.h.
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <linux/capability.h>
#include <sys/stat.h>
#include <sys/uio.h>  // RWF_NOAPPEND

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <source_location>
#include <span>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/proof/crucible.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "tools/parser_proof/io_ghost.h"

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
uint64_t Any64(const void *absl_nonnull name) {
  return static_cast<uint64_t>(CrucibleInt64(name));
}

namespace {

// An errno lies in the status's code, above Abseil's own codes: no text and no
// payload, which crux would have to follow and nothing decides by.
constexpr int kErrnoBase = 1000;
constexpr int kMaxErrno = 4095;  // include/linux/err.h:MAX_ERRNO (Linux v6.18)

absl::Status OfErrno(int error) {
  return {static_cast<absl::StatusCode>(kErrnoBase + error), ""};
}

}  // namespace

absl::Status AnyErrno() {
  int error = static_cast<int>(Any32("errno"));
  Assume(error > 0 && error <= kMaxErrno);
  return OfErrno(error);
}

namespace {

// Whether a step of the switch to the caller is refused, on the way or back.
bool StepIsRefused(const void *absl_nonnull name) {
  if (Either(name)) return false;
  if (g_io.back) {
    g_io.ending = true;
  } else {
    g_io.refused = g_io.back = true;
  }
  return true;
}

bool Holds(int capability) {
  return CapabilitySet::FromKernel(g_io.effective).Has(capability);
}

// A write of `bytes` at `at`: an errno, or any count of them. An errno says
// here that the file has taken none. Of a file that is written through (chattr
// +S, a mount with `sync`) that is not so: the error is the sync's, and the
// bytes are in the file (include/linux/fs.h:generic_write_sync, Linux v6.18;
// dcfs/write_file_test.cc has the case).
absl::StatusOr<size_t> AnyWrite(std::span<const char> bytes, off_t at) {
  std::span<const char> rest = g_io.data.subspan(g_io.taken);
  Check(g_io.as_caller, "write-as-the-caller");
  Check(!g_io.no_more || g_io.writes < g_io.most_writes, "one-write");
  Check(bytes.data() == rest.data() && bytes.size() == rest.size(),
        "write-of-the-rest");
  Check(at == g_io.offset + static_cast<off_t>(g_io.taken), "write-place");
  g_io.asked = true;
  if (Either("write")) return AnyErrno();
  size_t taken = Any64("taken");
  Assume(taken <= bytes.size());
  g_io.taken += taken;
  if (taken != 0) {
    g_io.file_size = std::max(g_io.file_size, at + static_cast<off_t>(taken));
  }
  ++g_io.writes;
  Assume(g_io.writes <= g_io.most_writes);
  return taken;
}

}  // namespace

}  // namespace dcfs

namespace bedrock {

absl::Status ErrnoToStatus(int error_number, std::string_view) {
  return dcfs::OfErrno(error_number);
}

absl::StatusOr<int> GetErrnoFromStatus(const absl::Status &status) {
  if (status.ok()) return 0;
  return status.raw_code() - dcfs::kErrnoBase;
}

}  // namespace bedrock

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, as
// the symbols they override (the `__asm__` of each).
uid_t FsUid() __asm__("_ZN7bedrock8syscalls5fsuidEv");
gid_t FsGid() __asm__("_ZN7bedrock8syscalls5fsgidEv");
absl::Status SetFsUid(uid_t uid) __asm__("_ZN7bedrock8syscalls8setfsuidEj");
absl::Status SetFsGid(gid_t gid) __asm__("_ZN7bedrock8syscalls8setfsgidEj");
absl::Status SetGroups(std::span<const gid_t> groups) __asm__(
    "_ZN7bedrock8syscalls9setgroupsENSt"
    "3__14spanIKjLm18446744073709551615EEE");
absl::StatusOr<int> GetGroups(int size, gid_t *absl_nullable list) __asm__(
    "_ZN7bedrock8syscalls9getgroupsEiPj");
mode_t SetUmask(mode_t mask) __asm__("_ZN7bedrock8syscalls5umaskEj");
absl::StatusOr<syscalls::CapabilitySets> CapGet() __asm__(
    "_ZN7bedrock8syscalls6capgetEv");
absl::Status CapSet(const syscalls::CapabilitySets &sets) __asm__(
    "_ZN7bedrock8syscalls6capsetERKNS0_14CapabilitySetsE");
[[noreturn]] void Exit(int) __asm__("_ZN7bedrock8syscalls5_ExitEi");

uid_t FsUid() { return g_io.fsuid; }
gid_t FsGid() { return g_io.fsgid; }

// security/commoncap.c:cap_task_fix_setuid (Linux v6.18).
// Pinned: CredentialsFactsTest.AnFsuidMovesTheFilesystemCapabilitiesAlone
// Pinned: CredentialsFactsTest.AnFsuidNeedsCapSetuidInTheEffectiveSet
absl::Status SetFsUid(uid_t uid) {
  if (StepIsRefused("setfsuid")) return AnyErrno();
  Check(Holds(CAP_SETUID), "setfsuid-capability");
  constexpr uint64_t kFilesystem = kFilesystemCapabilities.ToKernel();
  if (g_io.fsuid == 0 && uid != 0) g_io.effective &= ~kFilesystem;
  if (g_io.fsuid != 0 && uid == 0) {
    g_io.effective |= g_io.permitted & kFilesystem;
  }
  g_io.fsuid = uid;
  return absl::OkStatus();
}

// kernel/sys.c:__sys_setfsgid (Linux v6.18).
// Pinned: CredentialsFactsTest.AnFsgidAndGroupsChangeNoCapability
// Pinned: CredentialsFactsTest.AnFsgidAndGroupsNeedCapSetgidInTheEffectiveSet
absl::Status SetFsGid(gid_t gid) {
  if (StepIsRefused("setfsgid")) return AnyErrno();
  Check(Holds(CAP_SETGID), "setfsgid-capability");
  g_io.fsgid = gid;
  return absl::OkStatus();
}

// kernel/groups.c:SYSCALL_DEFINE2(setgroups) (Linux v6.18), pinned by the same
// two. One group: both sets have one (harness_run_as_caller.cc).
absl::Status SetGroups(std::span<const gid_t> groups) {
  if (StepIsRefused("setgroups")) return AnyErrno();
  Check(Holds(CAP_SETGID), "setgroups-capability");
  Check(groups.size() == 1, "setgroups-count");
  g_io.group = groups.front();
  return absl::OkStatus();
}

absl::StatusOr<int> GetGroups(int size, gid_t *absl_nullable list) {
  if (StepIsRefused("getgroups")) return AnyErrno();
  if (size != 0) *list = g_io.group;
  return 1;
}

// Permission bits alone, which the kernel keeps as they are.
// Pinned: UmaskFactsTest.OnlyThePermissionBitsAreKept
mode_t SetUmask(mode_t mask) {
  constexpr mode_t kPermissions = S_IRWXU | S_IRWXG | S_IRWXO;
  Check(mask <= kPermissions, "umask-bits");
  mode_t before = g_io.umask;
  g_io.umask = mask;
  return before;
}

absl::StatusOr<syscalls::CapabilitySets> CapGet() {
  if (StepIsRefused("capget")) return AnyErrno();
  syscalls::CapabilitySets sets;
  sets.effective = CapabilitySet::FromKernel(g_io.effective);
  sets.permitted = CapabilitySet::FromKernel(g_io.permitted);
  return sets;
}

// security/commoncap.c:cap_capset (Linux v6.18). None is refused here: nobody
// asks for a capability that is not permitted.
// Pinned: CredentialsFactsTest.ACapsetTakesWhatIsPermittedAndRefusesTheRest
absl::Status CapSet(const syscalls::CapabilitySets &sets) {
  if (StepIsRefused("capset")) return AnyErrno();
  // What is no capability is dropped.
  // Pinned: CredentialsFactsTest.ACapsetDropsWhatIsNoCapability
  constexpr uint64_t kAll = kEveryCapability.ToKernel();
  uint64_t effective = sets.effective.ToKernel() & kAll;
  uint64_t permitted = sets.permitted.ToKernel() & kAll;
  Check(sets.inheritable.ToKernel() == 0, "capset-inheritable");
  Check((permitted & ~g_io.permitted) == 0, "capset-permitted");
  Check((effective & ~permitted) == 0, "capset-effective");
  g_io.effective = effective;
  g_io.permitted = permitted;
  return absl::OkStatus();
}

// The end of the process: nothing of the run goes on.
void Exit(int) {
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
  return dcfs::AnyWrite(
      SpanOf(static_cast<const char *>(all.iov_base), all.iov_len), offset);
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
  // As absl/status/status.h has it.
  constexpr auto kInlined = [](int code) {
    return (static_cast<uintptr_t>(code) << 2) + 1;
  };
  RawStat raw = {.status = kInlined(0), .value = {}};
  raw.value.st_size = g_io.file_size;
  if (Either("fstat")) raw.status = kInlined(AnyErrno().raw_code());
  return raw;
}

// A status keeps no message: it would be text for a reader alone.
uintptr_t
NoMessage(uintptr_t inlined, std::string_view, std::source_location) __asm__(
    "_ZN4absl12lts_202608176Status21MakeRepFromStringViewEmNSt3__"
    "117basic_string_viewIcNS2_11char_traitsIcEEEENS2_15source_locationE");
uintptr_t NoMessage(uintptr_t inlined, std::string_view, std::source_location) {
  return inlined;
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
