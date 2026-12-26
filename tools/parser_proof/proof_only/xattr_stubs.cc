// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of its reads of xattrs: the calls on the
// backing filesystem, by the path of a descriptor, and the switch to the
// caller. Each stub checks what it is asked for and answers as the call does
// (listxattr(2), getxattr(2)) of the object of the ghost (xattr_ghost.h).

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "dcfs/as_caller.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_ghost.h"

namespace dcfs {

XattrGhost g_xattr;

ShortBytes AnyValue(size_t length) {
  ShortBytes any;
  any.length = length;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < length; ++i) {
    any.bytes[i] = static_cast<char>(Any32("byte"));
  }
  return any;
}

ShortBytes AnyName(size_t length) {
  ShortBytes any = AnyValue(length);
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < length; ++i) Assume(any.bytes[i] != '\0');
  return any;
}

int AnyError() {
  int error = static_cast<int>(Any32("error"));
  constexpr int kMostErrno = 4095;  // include/linux/err.h:MAX_ERRNO
  Assume(error > 0 && error <= kMostErrno);
  return error;
}

namespace {

// The paths' one byte after the slash that says the descriptor.
constexpr char kFirstFd = 'A';

// Before each call: whether it fails.
bool ThisCallFails(std::string_view path) {
  Check(path.size() == 2 && path[1] == static_cast<char>(kFirstFd + g_xattr.fd),
        "call-object");
  return g_xattr.calls++ == g_xattr.failing;
}

// A length that the call asks for alone, `length` being what its read meets.
size_t Sized(size_t length, Sizing sizing) {
  if (sizing == Sizing::kOneLess) return length == 0 ? 0 : length - 1;
  return sizing == Sizing::kOneMore ? length + 1 : length;
}

absl::Status DoesNotFit() {
  g_xattr.grew = true;
  return ErrnoToStatus(ERANGE, "");
}

// (Not std::copy: crux cannot follow a copy that is made vectors at a time.)
void CopyBytes(std::string_view from, std::span<signed char> to) {
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < from.size(); ++i) {
    to[i] = static_cast<signed char>(from[i]);
  }
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the names that
// are given by `__asm__`.

// "/proc/self/fd/N", with no digits for crux to follow.
std::string PathOfFd(const int &fd) __asm__(
    "_ZN4dcfs10ProcFdPathERKNS_14FileDescriptorE");
std::string PathOfFd(const int &fd) {
  std::string path = "/";
  path.push_back(static_cast<char>(kFirstFd + fd));
  return path;
}

// A static of a function, made once: there is one thread.
int GuardAcquire(const uint8_t *absl_nonnull guard) __asm__(
    "__cxa_guard_acquire");
int GuardAcquire(const uint8_t *absl_nonnull guard) {
  return *guard == 0 ? 1 : 0;
}
void GuardRelease(uint8_t *absl_nonnull guard) __asm__("__cxa_guard_release");
void GuardRelease(uint8_t *absl_nonnull guard) { *guard = 1; }

// BackingListxattr, whose `list` is a char * by listxattr(2)'s own shape.
absl::StatusOr<size_t>
ListOfNames(std::string_view path, signed char *absl_nullable list, size_t size) __asm__(
    "_ZN4dcfs16BackingListxattrENSt3__117basic_string_viewIcNS0_11char_"
    "traitsIcEEEEPcm");
absl::StatusOr<size_t> ListOfNames(std::string_view path,
                                   signed char *absl_nullable list,
                                   size_t size) {
  // A client's list is read as the client.
  Check(g_xattr.as_caller == (g_xattr.caller != 0), "list-as-another");
  if (ThisCallFails(path)) {
    g_xattr.failed = FailedCall::kList;
    return ErrnoToStatus(g_xattr.error, "");
  }
  size_t length = 0;
  std::span<const StoredXattr> all =
      std::span(g_xattr.xattrs).first(g_xattr.count);
  for (const StoredXattr &xattr : all) length += xattr.name.length + 1;
  if (size == 0) return Sized(length, g_xattr.list_sizing);
  if (length > size) return DoesNotFit();
  std::span<signed char> out = SpanOf(list, size);
  size_t at = 0;
  for (const StoredXattr &xattr : all) {
    CopyBytes(xattr.name.view(), out.subspan(at));
    at += xattr.name.length;
    out[at++] = 0;
  }
  return length;
}

absl::StatusOr<size_t> BackingGetxattr(std::string_view path,
                                       std::string_view name,
                                       void *absl_nullable value, size_t size) {
  bool fails = ThisCallFails(path);
  for (size_t i = 0; i < g_xattr.count; ++i) {
    const StoredXattr &xattr = g_xattr.xattrs[i];
    if (name != xattr.name.view()) continue;
    if (fails) {
      g_xattr.failed = FailedCall::kValue;
      g_xattr.failed_xattr = i;
      return ErrnoToStatus(g_xattr.error, "");
    }
    size_t length = xattr.value.length;
    if (size == 0) {
      return Sized(length,
                   i == g_xattr.raced ? g_xattr.value_sizing : Sizing::kExact);
    }
    if (length > size) return DoesNotFit();
    CopyBytes(xattr.value.view(),
              SpanOf(static_cast<signed char *>(value), size));
    return length;
  }
  Check(false, "value-of-no-name");
  return ErrnoToStatus(ENODATA, "");
}

// NOLINTEND(misc-use-internal-linkage)

// Refused, or the body once as the caller (harness_run_as_caller.cc).
absl::Status RunAsCaller(const Credentials &caller, CapabilitySet required,
                         RootCapabilities root,
                         absl::FunctionRef<void()> body) {
  Check(caller.uid == g_xattr.caller, "switch-caller");
  Check(!g_xattr.as_caller, "switch-in-a-switch");
  g_xattr.required = required;
  g_xattr.root = root;
  if (g_xattr.calls++ == g_xattr.failing) {
    g_xattr.failed = FailedCall::kSwitch;
    return ErrnoToStatus(g_xattr.error, "");
  }
  g_xattr.as_caller = true;
  ++g_xattr.bodies;
  body();
  g_xattr.as_caller = false;
  return absl::OkStatus();
}

}  // namespace dcfs
