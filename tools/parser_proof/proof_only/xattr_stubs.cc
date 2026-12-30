// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The edge of dcfs for the proofs of its reads of xattrs: the calls on the
// backing filesystem, by the path of a descriptor, and the switch to the
// caller. Each stub checks what it is asked for and answers as the call does
// (listxattr(2), getxattr(2)) of the object of the ghost (xattr_ghost.h).

#include <sys/types.h>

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
#include "dcfs/context.h"
#include "ringwork/co.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_ghost.h"

namespace dcfs {

XattrGhost g_xattr;

namespace {

constexpr uid_t kCaller = 1000;
constexpr gid_t kCallersGroup = 1001;
constexpr gid_t kCallersOtherGroup = 1002;

}  // namespace

Credentials XattrCaller() {
  return {.uid = kCaller,
          .gid = kCallersGroup,
          .groups = {kCallersOtherGroup},
          .capabilities = {}};
}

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

ShortBytes KnownName(std::string_view name) {
  ShortBytes known;
  known.length = name.size();
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < name.size(); ++i) known.bytes[i] = name[i];
  return known;
}

void AnotherMayChangeIt() {
  if (g_xattr.changed || g_xattr.calls != g_xattr.changes_at) return;
  g_xattr.xattrs[0] = g_xattr.then;
  g_xattr.changed = true;
}

bool XattrCallFails() {
  AnotherMayChangeIt();
  return g_xattr.calls++ == g_xattr.failing;
}

void AnotherIsServed() {
  if (g_xattr.request == nullptr) return;
  g_xattr.request->unique = Any64("unique-of-another");
  g_xattr.request->backing_calls = Any64("calls-of-another");
}

int AnyError() {
  int error = static_cast<int>(Any32("error"));
  constexpr int kMostErrno = 4095;  // include/linux/err.h:MAX_ERRNO
  Assume(error > 0 && error <= kMostErrno);
  return error;
}

namespace {

// `length` bytes, of which the first and the last are any.
ShortBytes WithAnyEnds(size_t length, const ShortBytes &ends) {
  ShortBytes some;
  some.length = length;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < length; ++i) some.bytes[i] = 'n';
  if (length == 0) return some;
  some.bytes[0] = ends.bytes[0];
  some.bytes[length - 1] = ends.bytes[1];
  return some;
}

}  // namespace

ShortBytes AnyLongValue(size_t length) {
  return WithAnyEnds(length, AnyValue(2));
}

ShortBytes AnyLongName(size_t length) {
  return WithAnyEnds(length, AnyName(2));
}

namespace {

// The paths' one byte after the slash that says the descriptor.
constexpr char kFirstFd = 'A';

// Before each call: whether it fails.
bool ThisCallFails(std::string_view path) {
  Check(path.size() == 2 && path[1] == static_cast<char>(kFirstFd + g_xattr.fd),
        "call-object");
  return XattrCallFails();
}

// A length that the call asks for alone, `length` being what its read meets.
size_t Sized(size_t length, Sizing sizing) {
  if (sizing == Sizing::kOneLess) return length == 0 ? 0 : length - 1;
  return sizing == Sizing::kOneMore ? length + 1 : length;
}

void Asks(AskedSizes &asked, size_t size) {
  Check(asked.count < AskedSizes::kMost, "asked-too-often");
  asked.sizes[asked.count++] = size;
}

size_t Tells(AskedSizes &asked, size_t length) {
  asked.told[asked.count - 1] = length;
  return length;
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
    "_ZN7bedrock10ProcFdPathERKNS_14FileDescriptorE");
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

namespace {

// listxattr(2).
absl::StatusOr<size_t> NamesOfIt(std::string_view path,
                                 signed char *absl_nullable list, size_t size) {
  // A client's list is read as the client.
  Check(g_xattr.as_caller == g_xattr.has_caller, "list-as-another");
  Asks(g_xattr.lists, size);
  if (ThisCallFails(path)) {
    g_xattr.failed = FailedCall::kList;
    return ErrnoToStatus(g_xattr.error, "");
  }
  size_t length = 0;
  std::span<const StoredXattr> all =
      std::span(g_xattr.xattrs).first(g_xattr.count);
  for (const StoredXattr &xattr : all) {
    if (xattr.gone == 0) length += xattr.name.length + 1;
  }
  if (size == 0) {
    return Tells(g_xattr.lists, Sized(length, g_xattr.list_sizing));
  }
  if (length > size) return DoesNotFit();
  std::span<signed char> out = SpanOf(list, size);
  size_t at = 0;
  for (const StoredXattr &xattr : all) {
    if (xattr.gone != 0) continue;
    CopyBytes(xattr.name.view(), out.subspan(at));
    at += xattr.name.length;
    out[at++] = 0;
  }
  return length;
}

}  // namespace

// BackingListxattr, whose `list` is a char * by listxattr(2)'s own shape. (One
// that a coroutine makes without a wait is refused.)
absl::StatusOr<size_t>
ListOfNames(std::string_view path, signed char *absl_nullable list, size_t size) __asm__(
    "_ZN7bedrock16BackingListxattrENSt3__117basic_string_viewIcNS0_11ch"
    "ar_traitsIcEEEEPcm");
absl::StatusOr<size_t> ListOfNames(std::string_view path,
                                   signed char *absl_nullable list,
                                   size_t size) {
  Check(g_xattr.request == nullptr || g_xattr.has_caller,
        "called-without-a-wait");
  return NamesOfIt(path, list, size);
}

namespace {

// getxattr(2).
absl::StatusOr<size_t> ValueOfIt(std::string_view path, std::string_view name,
                                 void *absl_nullable value, size_t size) {
  Asks(g_xattr.values, size);
  bool fails = ThisCallFails(path);
  g_xattr.read_as_caller = g_xattr.as_caller;
  for (size_t i = 0; i < g_xattr.count; ++i) {
    const StoredXattr &xattr = g_xattr.xattrs[i];
    if (name != xattr.name.view()) continue;
    if (fails) {
      g_xattr.failed = FailedCall::kValue;
      g_xattr.failed_xattr = i;
      return ErrnoToStatus(g_xattr.error, "");
    }
    if (xattr.gone != 0) return ErrnoToStatus(ENODATA, "");
    size_t length = xattr.value.length;
    if (size == 0) {
      return Tells(g_xattr.values,
                   Sized(length, i == g_xattr.raced ? g_xattr.value_sizing
                                                    : Sizing::kExact));
    }
    if (length > size) return DoesNotFit();
    CopyBytes(xattr.value.view(),
              SpanOf(static_cast<signed char *>(value), size));
    return length;
  }
  Check(false, "value-of-no-name");
  return ErrnoToStatus(ENODATA, "");
}

}  // namespace

}  // namespace dcfs

namespace bedrock {

// (One that a coroutine makes without a wait is refused.)
absl::StatusOr<size_t> BackingGetxattr(std::string_view path,
                                       std::string_view name,
                                       void *absl_nullable value, size_t size) {
  dcfs::Check(dcfs::g_xattr.request == nullptr || dcfs::g_xattr.as_caller,
              "called-without-a-wait");
  return dcfs::ValueOfIt(path, name, value, size);
}

}  // namespace bedrock

namespace dcfs {

co::Co<absl::StatusOr<size_t>>
WaitForValue(std::string_view path, std::string_view name, void *absl_nullable value, size_t size) __asm__(
    "_ZN2co8syscalls8getxattrENSt3__117basic_string_viewIcNS1_11char_traitsIc"
    "EEEES5_Pvm");
co::Co<absl::StatusOr<size_t>> WaitForValue(std::string_view path,
                                            std::string_view name,
                                            void *absl_nullable value,
                                            size_t size) {
  AnotherIsServed();
  co_return ValueOfIt(path, name, value, size);
}

co::Co<absl::StatusOr<size_t>>
WaitForNames(std::string_view path, void *absl_nullable list, size_t size) __asm__(
    "_ZN2co8syscalls9listxattrENSt3__117basic_string_viewIcNS1_11char_traitsI"
    "cEEEEPvm");
co::Co<absl::StatusOr<size_t>> WaitForNames(std::string_view path,
                                            void *absl_nullable list,
                                            size_t size) {
  AnotherIsServed();
  co_return NamesOfIt(path, static_cast<signed char *>(list), size);
}

// NOLINTEND(misc-use-internal-linkage)

// Refused, or the body once as the caller (dcfs/as_caller_test.cc).
absl::Status RunAsCaller(const Credentials &caller, CapabilitySet required,
                         RootCapabilities root,
                         absl::FunctionRef<void()> body) {
  Check(g_xattr.has_caller && caller.uid == kCaller &&
            caller.gid == kCallersGroup && caller.groups.size() == 1 &&
            caller.groups[0] == kCallersOtherGroup,
        "switch-caller");
  Check(!g_xattr.as_caller, "switch-in-a-switch");
  AnotherIsServed();
  g_xattr.required = required;
  g_xattr.root = root;
  if (XattrCallFails()) {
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
