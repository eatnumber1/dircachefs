// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the xattr calls (xattr_stubs.cc) keep for the harnesses of
// the functions that make them: the object's xattrs, which call fails and how,
// and what was asked for.
#ifndef TOOLS_PARSER_PROOF_XATTR_GHOST_H_
#define TOOLS_PARSER_PROOF_XATTR_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "absl/base/nullability.h"
#include "bedrock/capability_set.h"
#include "bedrock/credentials.h"
#include "dcfs/as_caller.h"

namespace dcfs {

struct RequestState;

inline constexpr size_t kMostXattrs = 2;
inline constexpr size_t kMostXattrBytes = 3;

// Room for a name or a value. (A multiple of eight, so that ShortBytes has no
// padding, which crux refuses to copy.)
inline constexpr size_t kXattrRoom = 32;

struct ShortBytes {
  std::array<char, kXattrRoom> bytes = {};
  size_t length = 0;
  std::string_view view() const { return {bytes.data(), length}; }
};

// Lengths of names and values. libc++ keeps a string of up to 22 bytes inside
// the object and leaves the rest of it unwritten, which crux refuses to copy;
// of a longer one, less the one byte that a sizing may take, every byte is
// written.
inline constexpr size_t kLong = 24;
inline constexpr size_t kLonger = 25;

struct StoredXattr {
  ShortBytes name;
  ShortBytes value;
  // Not 0: listed no more, and a read of it finds none. (A word, so that
  // nothing here is padding.)
  uint64_t gone = 0;
};

// A call that asks for a length (size 0) and the one that then reads: what the
// first says beside the length that the second meets.
enum class Sizing { kExact, kOneLess, kOneMore };

// The calls for a list, or for a value, in turn: the size that each gave, and
// the length that one of size 0 was answered.
struct AskedSizes {
  static constexpr size_t kMost = 4;  // chosen: one more than dcfs makes
  std::array<size_t, kMost> sizes = {};
  std::array<size_t, kMost> told = {};
  size_t count = 0;
};

// Which call failed.
enum class FailedCall { kNone, kList, kValue, kSwitch, kChange };

struct XattrGhost {
  // The object, by the number of a descriptor on it.
  int fd = 0;
  std::array<StoredXattr, kMostXattrs> xattrs = {};
  size_t count = 0;

  // The call that fails, counted from 0 (none: -1), and its errno; and how a
  // sizing of the list and of the xattr `raced` differs from its read.
  int calls = 0;
  int failing = -1;
  int error = 0;
  Sizing list_sizing = Sizing::kExact;
  Sizing value_sizing = Sizing::kExact;
  size_t raced = 0;
  // Another request that changes the first xattr, whole, before the call
  // `changes_at` (none: -1) or where AnotherMayChangeIt is asked after as many:
  // into what, and whether it did.
  int changes_at = -1;
  StoredXattr then = {};
  bool changed = false;
  // Whether a call failed so, for a value of which xattr; and whether a read
  // met more than its sizing had said.
  FailedCall failed = FailedCall::kNone;
  size_t failed_xattr = 0;
  bool grew = false;
  // Whether the last read of a value was the caller's.
  bool read_as_caller = false;
  AskedSizes lists = {};
  AskedSizes values = {};

  // The switch to the caller (as_caller.h), who is XattrCaller() where there is
  // one to be: how often its body ran, and whether it runs.
  bool has_caller = false;
  int bodies = 0;
  bool as_caller = false;
  CapabilitySet required;
  RootCapabilities root = RootCapabilities::kTheDaemons;

  // The request, whose state another may have during a call that is waited for,
  // where a coroutine is proved.
  RequestState *absl_nullable request = nullptr;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern XattrGhost g_xattr __asm__("proof_xattr_ghost");

// The one whose request it is: no part of it is root's.
Credentials XattrCaller();

// Whether the call that is made now fails. Each stub of a call asks it once.
bool XattrCallFails();
// Where a call is waited for: another request is served.
void AnotherIsServed();
// Where a call is made, or the cache asked: the other request, if it is due.
void AnotherMayChangeIt();
// The bytes of a known name.
ShortBytes KnownName(std::string_view name);
// Any bytes, `length` of them: a value's, or a name's, which has no NUL.
ShortBytes AnyValue(size_t length);
ShortBytes AnyName(size_t length);
// `length` bytes, none or kLong or kLonger, of which the first and the last are
// any.
ShortBytes AnyLongValue(size_t length);
ShortBytes AnyLongName(size_t length);
// Any errno the kernel has.
int AnyError();

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_XATTR_GHOST_H_
