// Known-bad header of door_defined_in_tu.query, read as
// dcfs/backing_syscalls.h: doors it declares that
// door_defined_in_tu_bad.cc, read as dcfs/backing_syscalls.cc, does not
// define. Each declaration form here is one a text scan of the header got
// wrong; the compiler sees through each.
#ifndef TOOLS_STYLE_MATCHERS_DOOR_DEFINED_IN_TU_BAD_H_
#define TOOLS_STYLE_MATCHERS_DOOR_DEFINED_IN_TU_BAD_H_

#include <concepts>

#include "absl/status/status.h"

namespace dcfs::door_tu_bad {

absl::Status WithNoexcept(int fd) noexcept;  // HIT

auto WithTrailingReturn(int fd) -> absl::Status;  // HIT

absl::Status WithAttribute(int fd) __attribute__((noinline));  // HIT

// Defined only in another namespace of the source.
absl::Status DefinedInOther(int fd);  // HIT

// Defined only as ::DefinedAtGlobal, under a using-directive.
absl::Status DefinedAtGlobal(int fd);  // HIT

template <typename T>
  requires std::integral<T>
absl::Status Constrained(T fd);  // HIT

inline namespace v1 {

absl::Status InInlineNamespace(int fd);  // HIT

}  // namespace v1

// The only bodies of these names are an anonymous-namespace helper's and a
// class member's.
absl::Status HelperOnly(int fd);  // HIT
absl::Status MemberOnly(int fd);  // HIT

// Defined only in a third file the source includes, which
// backing_door_guard.query does not read.
absl::Status DefinedInThirdFile(int fd);  // HIT

// Not doors by the predicate: a member and a friend of a class.
class Holder {
 public:
  absl::Status Member(int fd);
  friend absl::Status Befriended(Holder holder);
};

}  // namespace dcfs::door_tu_bad

#endif  // TOOLS_STYLE_MATCHERS_DOOR_DEFINED_IN_TU_BAD_H_
