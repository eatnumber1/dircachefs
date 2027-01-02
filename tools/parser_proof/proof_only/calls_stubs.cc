// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of the functions of dcfs/backing.cc that make
// one kind of call on an open file: the switch to the caller, as
// harness_run_as_caller.cc proves it, and the calls. Each stub returns any
// answer its call may give, and checks what it is asked for (calls_ghost.h).
#include <fcntl.h>
#include <linux/fs.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "dcfs/as_caller.h"
#include "dcfs/disk_wait.h"
#include "tools/parser_proof/calls_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

CallsGhost g_calls;

namespace {

// (A FileDescriptor is its number, which only bedrock may ask for.)
int NumberOf(const FileDescriptor &fd) {
  static_assert(sizeof(fd) == sizeof(int));
  return *reinterpret_cast<const int *>(&fd);
}

// Before a call on `fd`.
void CheckMayCall(const FileDescriptor &fd) {
  Check(NumberOf(fd) == kFirstFd, "another-descriptor");
  Check(g_calls.as_caller == g_calls.switches, "not-as-the-caller");
  Check(g_calls.error == 0, "called-after-a-failure");
}

absl::Status AnyFailure() {
  absl::Status failed = AnyErrno();
  g_calls.error = CarriedErrno(failed);
  return failed;
}

}  // namespace

absl::Status RunAsCaller(const Credentials &caller, CapabilitySet required,
                         RootCapabilities root, DiskRef<void()> body) {
  Check(g_calls.switches && !g_calls.refused && g_calls.calls == 0,
        "another-switch");
  Check(caller.uid == g_calls.caller, "another-caller");
  Check(required.ToKernel() == g_calls.required, "another-requirement");
  Check(root == g_calls.root, "another-root");
  if (Either("switch")) {
    g_calls.refused = true;
    return AnyFailure();
  }
  g_calls.as_caller = true;
  body();
  g_calls.as_caller = false;
  return absl::OkStatus();
}

}  // namespace dcfs

namespace bedrock {

// An errno, or any count of the bytes that the file has there, none of them
// only at its end (fs/read_write.c, Linux v6.18: a read of a file).
absl::StatusOr<size_t> BackingPread(const FileDescriptor &fd,
                                    void *absl_nonnull buf, size_t count,
                                    off_t offset) {
  dcfs::CheckMayCall(fd);
  dcfs::Check(!dcfs::g_calls.at_end, "read-after-the-end");
  dcfs::Assume(!dcfs::g_calls.at_end);
  dcfs::Check(
      offset == dcfs::g_calls.offset + static_cast<off_t>(dcfs::g_calls.taken),
      "another-place");
  dcfs::Check(count == dcfs::g_calls.size - dcfs::g_calls.taken,
              "another-count");
  ++dcfs::g_calls.calls;
  if (dcfs::Either("pread")) return dcfs::AnyFailure();
  size_t taken = dcfs::Any64("taken");
  dcfs::Assume(taken <= count &&
               dcfs::g_calls.taken + taken <= dcfs::g_calls.file_size);
  dcfs::Assume(taken != 0 || count == 0 ||
               dcfs::g_calls.taken == dcfs::g_calls.file_size);
  std::span<char> to = SpanOf(static_cast<char *>(buf), count);
  for (size_t i = 0; i < dcfs::kMostRead && i < taken; ++i) {
    to[i] = dcfs::g_calls.bytes.at(dcfs::g_calls.taken + i);
  }
  dcfs::g_calls.taken += taken;
  dcfs::g_calls.at_end = taken == 0;
  return taken;
}

absl::StatusOr<size_t> BackingCopyFileRange(const FileDescriptor &fd_in,
                                            off_t off_in,
                                            const FileDescriptor &fd_out,
                                            off_t off_out, size_t len,
                                            unsigned int flags) {
  dcfs::CheckMayCall(fd_in);
  dcfs::Check(dcfs::NumberOf(fd_out) == dcfs::kSecondFd,
              "another-descriptor-out");
  dcfs::Check(off_in == dcfs::g_calls.offset &&
                  off_out == dcfs::g_calls.offset_out &&
                  len == dcfs::g_calls.size && flags == dcfs::g_calls.flags,
              "another-copy");
  ++dcfs::g_calls.calls;
  if (dcfs::Either("copy")) return dcfs::AnyFailure();
  dcfs::g_calls.count = dcfs::Any64("count");
  dcfs::Assume(dcfs::g_calls.count <= len);
  return dcfs::g_calls.count;
}

absl::Status BackingPosixFadvise(const FileDescriptor &fd, off_t offset,
                                 off_t len, int advice) {
  dcfs::CheckMayCall(fd);
  auto asked_length = static_cast<off_t>(dcfs::g_calls.size);
  dcfs::Check(advice == POSIX_FADV_WILLNEED && offset == dcfs::g_calls.offset &&
                  len == asked_length,
              "another-hint");
  ++dcfs::g_calls.calls;
  if (dcfs::Either("fadvise")) return dcfs::AnyFailure();
  return absl::OkStatus();
}

absl::Status BackingFallocate(const FileDescriptor &fd, int mode, off_t offset,
                              off_t len) {
  dcfs::CheckMayCall(fd);
  int asked = static_cast<int>(dcfs::g_calls.flags);
  auto asked_length = static_cast<off_t>(dcfs::g_calls.size);
  dcfs::Check(
      mode == asked && offset == dcfs::g_calls.offset && len == asked_length,
      "another-fallocate");
  ++dcfs::g_calls.calls;
  if (dcfs::Either("fallocate")) return dcfs::AnyFailure();
  return absl::OkStatus();
}

}  // namespace bedrock

namespace dcfs {

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name.

// (bedrock/syscalls.cc has it so: the number, and -1 is the errno.)
absl::StatusOr<int>
CallWithFd(const FileDescriptor &fd, absl::FunctionRef<int(int)> call, std::string_view) __asm__(
    "_ZN7bedrock8syscalls12call_with_fdERKNS_14FileDescriptorEN4absl12l"
    "ts_2026081711FunctionRefIFiiEEENSt3__117basic_string_viewIcNS9_11ch"
    "ar_traitsIcEEEE");
absl::StatusOr<int> CallWithFd(const FileDescriptor &fd,
                               absl::FunctionRef<int(int)> call,
                               std::string_view) {
  CheckMayCall(fd);
  int result = call(NumberOf(fd));
  if (result == -1) return AnyFailure();
  return result;
}
// NOLINTEND(misc-use-internal-linkage)

namespace {

// The buffer of an ioctl: its first bytes are the input, the others zero, of as
// many as any request of the allowlist has. A filesystem may write any of them,
// also when it fails.
void UseBuffer(void *absl_nullable buf) {
  std::span<char> all = SpanOf(static_cast<char *>(buf), FSLABEL_MAX);
  for (size_t i = 0; i < kWatched.size(); ++i) {
    char &byte = all[kWatched.at(i)];
    Check(byte == g_calls.in.at(i), "another-input");
    byte = static_cast<char>(Any32("byte"));
    g_calls.out.at(i) = byte;
  }
}

// The same of a get of the label: a filesystem writes as many bytes as it
// likes, any at all, and leaves the others as they are. The second call may
// find another label.
void UseLabel(void *absl_nullable buf) {
  std::span<char> all = SpanOf(static_cast<char *>(buf), FSLABEL_MAX);
  Check(g_calls.calls <= 2, "asked-thrice");
  bool again = g_calls.calls == 2;
  WrittenLabel &written = again ? g_calls.labels[1] : g_calls.labels[0];
  g_calls.label_stays = again && Either("label-stays");
  if (g_calls.label_stays) {
    written = g_calls.labels[0];
  } else {
    written.size = Any32UpTo("written", FSLABEL_MAX);
    for (char &byte : written.bytes) byte = static_cast<char>(Any32("byte"));
  }
  for (size_t i = 0; i < kLabelRoom; ++i) {
    if (i < written.size) all[i] = written.bytes.at(i);
  }
}

void UseFlag(const uint32_t *absl_nullable flag) {
  Check((flag == nullptr) == g_calls.null_argument, "another-address");
  if (flag != nullptr) Check(*flag == g_calls.flags, "another-flag");
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name.
int Ioctl(int fd, uint64_t request,
          void *absl_nullable argument) __asm__("ioctl");
int Ioctl(int fd, uint64_t request, void *absl_nullable argument) {
  Check(fd == kFirstFd && request == g_calls.request, "another-ioctl");
  ++g_calls.calls;
  if (g_calls.on_flag) {
    UseFlag(static_cast<const uint32_t *>(argument));
  } else if (g_calls.on_label) {
    UseLabel(argument);
  } else {
    UseBuffer(argument);
  }
  int result = static_cast<int>(Any32("result"));
  Assume(result >= -1);
  return result;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
