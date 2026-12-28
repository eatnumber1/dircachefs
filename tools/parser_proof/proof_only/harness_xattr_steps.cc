// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proofs of dcfs's reads and changes of xattrs assume of the calls on
// the backing filesystem (xattr_stubs.cc, xattr_change_stubs.cc), against the
// stand-ins that are proved against the kernel's own code
// (tools/kernel_proof/xattr_calls.h).
//
// Proved, for an object of any type and any caller, for one name of each prefix
// that the kernel knows, for a value of up to three bytes and room for up to
// four (of a name that is not in "user.", one byte and room for one), for up to
// two names of two bytes, and for anything that goes wrong: one run of a stub
// answers what the stand-in answers, the errno too, with the same bytes, and
// leaves the xattr as the stand-in leaves it.
// - The stub of a read is told that the call fails only where the kernel
// refuses
//   for another reason than what the object has. So that there is no such xattr
//   (ENODATA), and that it does not fit (ERANGE), it says by itself, and where
//   the kernel does.
// - The stub of a change is told of every failure: that the xattr is there
//   (XATTR_CREATE) or is not (XATTR_REPLACE, a remove) too. Untold, it also
//   lets a change succeed that the kernel refuses for that, which is more than
//   the kernel does, and no less.
//
// Not covered: another request between two calls, which the stubs have
// (AnotherMayChangeIt, Sizing); the bytes after the second, which the stand-ins
// do not keep; what the filesystem makes of a value that is set, which the
// harnesses take to be any; and what xattr_calls.h says is not.

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "tools/kernel_proof/xattr_calls.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_change_ghost.h"
#include "tools/parser_proof/xattr_ghost.h"

namespace dcfs {
namespace {

// The run takes one of these (CALL).
enum class Call { kGet, kList, kSet, kRemove };
constexpr Call kCall = CALL;

// The most that a value has here, in bytes: more than the stand-ins keep.
constexpr size_t kMostValue = kXattrBytes + 1;
// The most room that a call has here: more than the longest value and list.
constexpr size_t kMostRoom = 6;

// One name of each prefix (fs/xattr.c:xattr_permission).
constexpr std::array<std::string_view, 4> kNames = {"user.n", "trusted.n",
                                                    "security.n", "system.n"};

int64_t AnyRefusal(const void *absl_nonnull name) {
  // include/linux/err.h:MAX_ERRNO
  constexpr int64_t kMostErrno = 4095;
  auto refusal = static_cast<int32_t>(Any32(name));
  Assume(refusal <= 0 && refusal >= -kMostErrno);
  return refusal;
}

XattrBytes BytesOf(const ShortBytes &bytes) {
  return {.length = bytes.length, .first = {bytes.bytes[0], bytes.bytes[1]}};
}

// Whether the first bytes are the same, of those that there are.
bool SameBytes(const XattrBytes &a, const XattrBytes &b) {
  return a.length == b.length && (a.length < 1 || a.first[0] == b.first[0]) &&
         (a.length < 2 || a.first[1] == b.first[1]);
}

struct World {
  XattrObject object;
  struct XattrCaller caller;
  XattrFate fate;
};

// Any object that has `value` and `names`, any caller and any fate.
World AnyWorld(const ShortBytes &value, const XattrBytes &names) {
  return {.object = {.mode = Any32("mode"),
                     .unchangeable = Either("unchangeable"),
                     .mount_refusal = AnyRefusal("mount-refusal"),
                     .has_xattrs = Either("has-xattrs"),
                     .has_prefix = Either("has-prefix"),
                     .sockets_have_users = Either("sockets-have-users"),
                     .there = Either("there"),
                     .value = BytesOf(value),
                     .names = names},
          .caller = {.admin = Either("admin"),
                     .owner = Either("owner"),
                     .read_refusal = AnyRefusal("read-refusal"),
                     .write_refusal = AnyRefusal("write-refusal")},
          .fate = {.no_memory = Either("no-memory"),
                   .refusal = AnyRefusal("refusal")}};
}

// The stubs' object has the same xattr, and their next call fails as told.
void Tell(const World &world, std::string_view name, const ShortBytes &value,
          bool fails, int64_t answer) {
  g_xattr = {};
  g_xattr_change = {};
  g_xattr.count = 1;
  g_xattr.xattrs[0] = {.name = KnownName(name),
                       .value = value,
                       .gone = world.object.there ? 0U : 1U};
  g_xattr.failing = fails ? 0 : -1;
  g_xattr.error = static_cast<int>(-answer);
}

// What a stub answers, as the kernel does.
int64_t AnswerOf(const absl::StatusOr<size_t> &answer) {
  return answer.ok() ? static_cast<int64_t>(*answer)
                     : -int64_t{CarriedErrno(answer.status())};
}
int64_t AnswerOf(const absl::Status &answer) {
  return answer.ok() ? 0 : -int64_t{CarriedErrno(answer)};
}

void CheckVacuity(int64_t answer) {
#ifdef VACUITY_ACCEPT
  Check(answer < 0, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(answer >= 0, "vacuity-refuse");
#endif
  static_cast<void>(answer);
}

// Of a read into `room` bytes: both answer the same, and give the same bytes.
void CheckRead(int64_t answer, const XattrBytes &bytes,
               const absl::StatusOr<size_t> &stubs, size_t room,
               std::span<const char> buffer) {
  Check(AnswerOf(stubs) == answer, "answer");
  if (answer > 0 && room != 0) {
    Check(SameBytes(bytes, {.length = static_cast<size_t>(answer),
                            .first = {buffer[0], buffer[1]}}),
          "bytes");
  }
  CheckVacuity(answer);
}

void ProveGet(std::string_view name, size_t length, size_t room) {
  ShortBytes value = AnyValue(length);
  World world = AnyWorld(value, {});
  XattrBytes bytes = {};
  int64_t answer =
      KernelGetxattr(world.object, world.caller, name, room, bytes, world.fate);

  bool too_long = room != 0 && length > room;
  bool by_itself = (answer == -ENODATA && !world.object.there) ||
                   (answer == -ERANGE && world.object.there && too_long);
  Tell(world, name, value, answer < 0 && !by_itself, answer);
  std::array<char, kMostRoom> buffer = {};
  absl::StatusOr<size_t> stubs = bedrock::BackingGetxattr(
      ProcFdPath(NumberedFd(kPathFd)), name, buffer.data(), room);
  CheckRead(answer, bytes, stubs, room, buffer);
}

// The stub has no rule of a name's prefix: the others are read once.
void ProveGets(std::string_view name) {
  if (name != kNames[0]) {
    ProveGet(name, 1, 1);
    return;
  }
  for (size_t length = 0; length <= kMostValue; ++length) {
    for (size_t room = 0; room <= kMostValue + 1; ++room) {
      ProveGet(name, length, room);
    }
  }
}

void ProveList(size_t count, size_t room) {
  // Two bytes and a NUL each.
  constexpr size_t kEach = 3;
  // The object's names, of which the last `count` are still there.
  std::array<ShortBytes, kMostXattrs> all = {AnyName(kEach - 1),
                                             AnyName(kEach - 1)};
  size_t gone = kMostXattrs - count;
  XattrBytes names = {};
  if (count > 0) names = BytesOf(all[gone]);
  names.length = count * kEach;
  World world = AnyWorld({}, names);
  XattrBytes bytes = {};
  int64_t answer = KernelListxattr(world.object, room, bytes, world.fate);

  bool too_long = room != 0 && names.length > room;
  bool by_itself = answer == -ERANGE && too_long;
  Tell(world, "", {}, answer < 0 && !by_itself, answer);
  g_xattr.count = kMostXattrs;
  for (size_t i = 0; i < kMostXattrs; ++i) {
    g_xattr.xattrs[i] = {
        .name = all[i], .value = {}, .gone = i < gone ? 1U : 0U};
  }
  std::array<char, kMostRoom> buffer = {};
  absl::StatusOr<size_t> stubs = bedrock::BackingListxattr(
      ProcFdPath(NumberedFd(kPathFd)), buffer.data(), room);
  CheckRead(answer, bytes, stubs, room, buffer);
}

// The change of g_xattr_change, by the path or by an open descriptor.
absl::Status Change(std::string_view name, const ShortBytes &value, int flags,
                    XattrFd by) {
  FileDescriptor fd = NumberedFd(by);
  std::array<uint8_t, kMostValue> bytes = {};
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < value.length; ++i) {
    bytes[i] = static_cast<uint8_t>(value.bytes[i]);
  }
  std::span<const uint8_t> of = std::span(bytes).first(value.length);
  if (by == kPathFd) {
    std::string path = ProcFdPath(fd);
    return kCall == Call::kSet ? bedrock::BackingSetxattr(path, name, of, flags)
                               : bedrock::BackingRemovexattr(path, name);
  }
  return kCall == Call::kSet ? bedrock::BackingFsetxattr(fd, name, of, flags)
                             : bedrock::BackingFremovexattr(fd, name);
}

void ProveChange(std::string_view name, size_t length, XattrFd by) {
  constexpr bool kRemove = kCall == Call::kRemove;
  ShortBytes before = AnyValue(1);
  ShortBytes value = AnyValue(length);
  uint32_t flags = Any32("flags");
  World world = AnyWorld(before, {});
  XattrObject after = world.object;
  int64_t answer =
      kRemove ? KernelRemovexattr(after, world.caller, name, world.fate)
              : KernelSetxattr(after, world.caller, name, BytesOf(value), flags,
                               world.fate);

  Tell(world, name, before, answer < 0, answer);
  g_xattr.as_caller = true;
  g_xattr_change.remove = kRemove;
  g_xattr_change.name = KnownName(name);
  g_xattr_change.value = value;
  g_xattr_change.flags = static_cast<int>(flags);
  g_xattr_change.after = {
      .name = KnownName(name), .value = value, .gone = kRemove ? 1U : 0U};
  absl::Status stubs = Change(name, value, static_cast<int>(flags), by);

  Check(AnswerOf(stubs) == answer, "answer");
  const StoredXattr &left = g_xattr.xattrs[0];
  Check((left.gone == 0) == after.there, "there");
  if (after.there) Check(SameBytes(BytesOf(left.value), after.value), "bytes");
  CheckVacuity(answer);
}

void ProveChanges(std::string_view name, size_t length) {
  ProveChange(name, length, kPathFd);
  ProveChange(name, length, kOpenFd);
}

void ProveLists() {
  for (size_t count = 0; count <= kMostXattrs; ++count) {
    for (size_t room = 0; room <= kMostRoom; ++room) ProveList(count, room);
  }
}

void ProveSets(std::string_view name) {
  for (size_t length = 0; length <= kMostValue; ++length) {
    ProveChanges(name, length);
  }
}

void Prove() {
  if (kCall == Call::kList) ProveLists();
  for (std::string_view name : kNames) {
    if (kCall == Call::kGet) ProveGets(name);
    if (kCall == Call::kSet) ProveSets(name);
    if (kCall == Call::kRemove) ProveChanges(name, 0);
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
