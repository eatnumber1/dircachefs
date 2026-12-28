// SPDX-License-Identifier: GPL-2.0-only OR PolyForm-Noncommercial-1.0.0
// The stand-ins for the calls on extended attributes (xattr_calls.cc) against
// the kernel's own code of them (xattr_glue.c), for crux-llvm.
//
// Proved, for getxattr, setxattr, removexattr and listxattr with any size and
// flags, on an object of any type and mode, for a caller of any rights, with a
// name in each of the kernel's four namespaces, with nothing after the prefix
// of each, in none, empty, and, in "user.", of the longest length and one more:
// - the kernel answers just what the stand-in does;
// - the caller's buffer has the bytes that the stand-in puts there, and no
//   others, and the object has the xattr that the stand-in leaves.
//
// Not covered:
// - a file system's own part. The glue has one, as the manual pages have it,
//   which may refuse with any error. So what CREATE and REPLACE do, and that a
//   buffer that is too small is ERANGE, is no proof about ext4, xfs, btrfs or
//   NFS;
// - what xattr_calls.h assumes: of ids that are not mapped, user namespaces,
//   bad inodes, other handlers and a file system without a listxattr;
// - the longest name, and one more, in a namespace that is not "user.";
// - of a value, more than its length and its first two bytes;
// - the walk to a path. The calls are the f* ones, and the others go on to the
//   same functions;
// - what inode_permission, inode_owner_or_capable and capable answer: any
//   answer is tried.

#include <linux/limits.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <climits>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "tools/kernel_proof/xattr_calls.h"
#include "tools/kernel_proof/xattr_glue.h"

// The calls crux-llvm gives a program (bedrock/proof/crucible.h has them
// too, which is not GPL code).
extern "C" {
void crucible_assume(uint8_t condition, const void *_Nonnull file, int line);
void crucible_assert(uint8_t condition, const void *_Nonnull what, int line);
int8_t crucible_int8_t(const void *_Nonnull name);
int32_t crucible_int32_t(const void *_Nonnull name);
int64_t crucible_int64_t(const void *_Nonnull name);
}

namespace dcfs {
namespace {

static_assert(sizeof(KernelProofBytes::first) == kXattrBytes);

enum class Call : uint32_t { kGet, kSet, kRemove, kList };
constexpr Call kCall = Call::CALL;

void Assume(bool condition) {
  crucible_assume(static_cast<uint8_t>(condition), __FILE__, 0);
}
void Check(bool condition, const void *_Nonnull what) {
  crucible_assert(static_cast<uint8_t>(condition), what, 0);
}
char AnyByte(const void *_Nonnull name) {
  return static_cast<char>(crucible_int8_t(name));
}
int32_t AnyBit(const void *_Nonnull name) { return crucible_int8_t(name) & 1; }

// An errno as a negative number, or 0.
int64_t AnyRefusal(const void *_Nonnull name) {
  // include/linux/err.h: MAX_ERRNO
  constexpr int64_t kMostErrno = 4095;
  int64_t refusal = crucible_int32_t(name);
  Assume(refusal <= 0 && refusal >= -kMostErrno);
  return refusal;
}

// A length that a file system can tell: the kernel's handlers answer an int.
KernelProofBytes AnyBytes(const void *_Nonnull length) {
  KernelProofBytes any = {
      .length = static_cast<uint64_t>(crucible_int64_t(length)),
      .first = {AnyByte("byte"), AnyByte("byte")}};
  Assume(any.length <= INT_MAX);
  return any;
}

uint32_t AnyMode() {
  auto mode = static_cast<uint32_t>(crucible_int32_t("mode"));
  uint32_t type = mode & S_IFMT;
  Assume(mode <= (S_IFMT | ALLPERMS) &&
         (type == S_IFREG || type == S_IFDIR || type == S_IFLNK ||
          type == S_IFSOCK || type == S_IFIFO || type == S_IFCHR ||
          type == S_IFBLK));
  return mode;
}

KernelProofXattrs AnyXattrs() {
  return {.mode = AnyMode(),
          .immutable = AnyBit("immutable"),
          .append_only = AnyBit("append-only"),
          .mount_refusal = AnyRefusal("mount-refusal"),
          .has_xattrs = AnyBit("has-xattrs"),
          .has_prefix = AnyBit("has-prefix"),
          .there = AnyBit("there"),
          .value = AnyBytes("value-length"),
          .names = AnyBytes("names-length"),
          .admin = AnyBit("admin"),
          .owner = AnyBit("owner"),
          .read_refusal = AnyRefusal("read-refusal"),
          .write_refusal = AnyRefusal("write-refusal"),
          .no_memory = AnyBit("no-memory"),
          .refusal = AnyRefusal("refusal")};
}

XattrBytes BytesOf(const KernelProofBytes &bytes) {
  return {.length = bytes.length, .first = {bytes.first[0], bytes.first[1]}};
}

XattrObject ObjectOf(const KernelProofXattrs &xattrs) {
  return {.mode = xattrs.mode,
          .unchangeable = xattrs.immutable != 0 || xattrs.append_only != 0,
          .mount_refusal = xattrs.mount_refusal,
          .has_xattrs = xattrs.has_xattrs != 0,
          .has_prefix = xattrs.has_prefix != 0,
          .sockets_have_users = kernel_proof_sockets_have_users() != 0,
          .there = xattrs.there != 0,
          .value = BytesOf(xattrs.value),
          .names = BytesOf(xattrs.names)};
}

// Whether the first bytes are the same, of those that there are.
bool SameBytes(const XattrBytes &a, const XattrBytes &b) {
  return a.length == b.length && (a.length < 1 || a.first[0] == b.first[0]) &&
         (a.length < 2 || a.first[1] == b.first[1]);
}

// The caller's memory: a buffer of its own bytes, or a value to set.
struct Arguments {
  KernelProofBytes bytes;
  uint32_t flags;
};

int64_t OfTheKernel(const void *_Nonnull name, Arguments &with) {
  switch (kCall) {
    case Call::kGet:
      return kernel_proof_getxattr(name, &with.bytes.first[0],
                                   with.bytes.length);
    case Call::kSet:
      return kernel_proof_setxattr(name, &with.bytes.first[0],
                                   with.bytes.length, with.flags);
    case Call::kRemove:
      return kernel_proof_removexattr(name);
    case Call::kList:
      return kernel_proof_listxattr(&with.bytes.first[0], with.bytes.length);
  }
  __builtin_unreachable();
}

int64_t OfTheStandIn(XattrObject &object, const XattrCaller &caller,
                     std::string_view name, size_t size, uint32_t flags,
                     XattrBytes &bytes, const XattrFate &fate) {
  switch (kCall) {
    case Call::kGet:
      return KernelGetxattr(object, caller, name, size, bytes, fate);
    case Call::kSet:
      return KernelSetxattr(object, caller, name, bytes, flags, fate);
    case Call::kRemove:
      return KernelRemovexattr(object, caller, name, fate);
    case Call::kList:
      return KernelListxattr(object, size, bytes, fate);
  }
  __builtin_unreachable();
}

// The buffer's bytes that `to` was not given are what they were.
bool BufferHas(const KernelProofBytes &buffer, const XattrBytes &to,
               const XattrBytes &before, bool written) {
  const XattrBytes &rest = before;
  char first = written && to.length > 0 ? to.first[0] : rest.first[0];
  char second = written && to.length > 1 ? to.first[1] : rest.first[1];
  return buffer.first[0] == first && buffer.first[1] == second;
}

// As a program has it: with a NUL at the end.
using NameInMemory = std::array<char, XATTR_NAME_MAX + 2>;
NameInMemory InMemory(std::string_view name) {
  NameInMemory memory = {};
  std::ranges::copy(name, memory.begin());
  return memory;
}

// Of the xattr `prefix` and then `rest`.
void Prove(std::string_view prefix, std::string_view rest) {
  KernelProofXattrs before = AnyXattrs();
  Arguments with = {
      .bytes = {.length = static_cast<uint64_t>(crucible_int64_t("size")),
                .first = {AnyByte("buffer"), AnyByte("buffer")}},
      .flags = static_cast<uint32_t>(crucible_int32_t("flags"))};
  XattrObject object = ObjectOf(before);
  XattrBytes buffer = BytesOf(with.bytes);

  NameInMemory name = InMemory(prefix);
  std::ranges::copy(rest, std::span(name).subspan(prefix.size()).begin());
  NameInMemory only_prefix = InMemory(prefix);
  NameInMemory only_rest = InMemory(rest);
  kernel_proof_begin(&before, only_prefix.data(), only_rest.data());
  int64_t answer = OfTheKernel(name.data(), with);
  KernelProofXattrs after = {};
  kernel_proof_read(&after);

  XattrBytes bytes = buffer;
  int64_t of_the_stand_in = OfTheStandIn(
      object,
      {.admin = before.admin != 0,
       .owner = before.owner != 0,
       .read_refusal = before.read_refusal,
       .write_refusal = before.write_refusal},
      std::string_view(name.data(), prefix.size() + rest.size()), buffer.length,
      with.flags, bytes,
      {.no_memory = before.no_memory != 0, .refusal = before.refusal});
  Check(answer == of_the_stand_in, "answer");
  bool written = (kCall == Call::kGet || kCall == Call::kList) &&
                 of_the_stand_in > 0 && buffer.length != 0;
  Check(BufferHas(with.bytes, bytes, buffer, written), "buffer");
  Check((after.there != 0) == object.there, "there");
  if (object.there) {
    Check(SameBytes(BytesOf(after.value), object.value), "value");
  }
#ifdef VACUITY
  Check(answer <= 0, "vacuity-told");
  Check(answer != 0, "vacuity-done");
  Check(answer >= 0, "vacuity-refused");
#endif
}

// What a run has a name of.
enum class Name : uint32_t {
  kUser,
  kTrusted,
  kSecurity,
  kSystem,
  kNoPrefix,
  kOnlyUser,
  kOnlyTrusted,
  kOnlySecurity,
  kOnlySystem,
  kEmpty,
  kLongest,
  kTooLong,
};

// As many "n" as make a name of XATTR_NAME_MAX + 1, with "user.".
constexpr std::string_view kUserPrefix = "user.";
constexpr auto kLong = [] {
  std::array<char, XATTR_NAME_MAX + 1 - kUserPrefix.size()> all = {};
  std::ranges::fill(all, 'n');
  return all;
}();

void ProveAny() {
  // clang would make one call of these, with a name that crux cannot read.
  switch (static_cast<Name>(crucible_int32_t("name"))) {
    case Name::kUser:
      [[clang::nomerge]] Prove(kUserPrefix, "n");
      break;
    case Name::kTrusted:
      [[clang::nomerge]] Prove("trusted.", "n");
      break;
    case Name::kSecurity:
      [[clang::nomerge]] Prove("security.", "n");
      break;
    case Name::kSystem:
      [[clang::nomerge]] Prove("system.", "n");
      break;
    case Name::kNoPrefix:
      [[clang::nomerge]] Prove("", "n");
      break;
    case Name::kOnlyUser:
      [[clang::nomerge]] Prove(kUserPrefix, "");
      break;
    case Name::kOnlyTrusted:
      [[clang::nomerge]] Prove("trusted.", "");
      break;
    case Name::kOnlySecurity:
      [[clang::nomerge]] Prove("security.", "");
      break;
    case Name::kOnlySystem:
      [[clang::nomerge]] Prove("system.", "");
      break;
    case Name::kEmpty:
      [[clang::nomerge]] Prove("", "");
      break;
    case Name::kLongest:
      [[clang::nomerge]] Prove(kUserPrefix, {kLong.data(), kLong.size() - 1});
      break;
    case Name::kTooLong:
      [[clang::nomerge]] Prove(kUserPrefix, {kLong.data(), kLong.size()});
      break;
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::ProveAny();
  return 0;
}
