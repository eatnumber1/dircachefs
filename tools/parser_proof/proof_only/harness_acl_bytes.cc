// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What dcfs reads of the bytes that an NFSv4 server's list comes in
// (dcfs/nfs4_acl.cc: PosixAclOf, as it is), for crux-llvm.
//
// Proved, for any bytes of any size up to kMostBytes, for a file and for a
// directory:
// - no byte before them or after them is read: they are an allocation of their
//   size, and crux refuses an access outside one;
// - they are refused exactly if they are no whole list: if they end before the
//   count, or before the end of an entry that the count promises. (Bytes after
//   the last entry are passed over.)
//
// The bytes are any, but they are divided into cases by what decides the way
// through the code: the count, and each entry's kind (Kind) and length.
//
// Not covered:
// - more bytes, so more than two entries, and a longer name than of 20 bytes;
// - what absl::SimpleAtoi reads of a number (acl_number_stub.cc);
// - what the ACL says (harness_acl_access.cc).

#include <linux/nfs4.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
#include "bedrock/span_of.h"
#include "dcfs/nfs4_acl.h"
#include "tools/parser_proof/acl_common.h"
#include "tools/parser_proof/acl_number.h"

namespace dcfs {
namespace {

#ifdef FEW_BYTES
[[maybe_unused]] constexpr size_t kMostBytes = 28;
#else
[[maybe_unused]] constexpr size_t kMostBytes = 40;
#endif
constexpr size_t kMostEntries = 2;
static_assert(kMostEntries <= NumberGhost::kMost);

// What an entry is about. Together they are every entry.
enum class Kind {
  kForLog,
  kForChildren,
  kOwner,
  kOwningGroup,
  kEveryone,
  kUser,         // by a number that fits in 32 bits and may be one's
  kGroup,        // by a number that fits in 32 bits and may be one's
  kNoId,         // by the number of no user and no group
  kLargeNumber,  // digits, more than fit
  kName,         // none of the above
};
constexpr auto kKinds = std::to_array<Kind>(
    {Kind::kForLog, Kind::kForChildren, Kind::kOwner, Kind::kOwningGroup,
     Kind::kEveryone, Kind::kUser, Kind::kGroup, Kind::kNoId,
     Kind::kLargeNumber, Kind::kName});

constexpr std::string_view kOwnerName = "OWNER@";
constexpr std::string_view kGroupName = "GROUP@";
constexpr std::string_view kEveryoneName = "EVERYONE@";

bool IsNumber(Kind kind) {
  return kind == Kind::kUser || kind == Kind::kGroup || kind == Kind::kNoId ||
         kind == Kind::kLargeNumber;
}

Number NumberOf(Kind kind) {
  if (kind == Kind::kLargeNumber) return Number::kTooLarge;
  return kind == Kind::kNoId ? Number::kNoId : Number::kId;
}

// Whether an entry of `kind` may have a name of `length` bytes.
bool MayHaveLength(Kind kind, size_t length) {
  if (kind == Kind::kOwner) return length == kOwnerName.size();
  if (kind == Kind::kOwningGroup) return length == kGroupName.size();
  if (kind == Kind::kEveryone) return length == kEveryoneName.size();
  return !IsNumber(kind) || length > 0;
}

bool Is(std::span<const char> name, std::string_view text) {
  if (name.size() != text.size()) return false;
  bool same = true;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < text.size(); ++i) same &= name[i] == text[i];
  return same;
}

bool AllDigits(std::span<const char> name) {
  bool digits = true;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (char c : name) digits &= c >= '0' && c <= '9';
  return digits;
}

// Makes `name`, any bytes, any name of an entry of `kind`.
void PutName(std::span<char> name, Kind kind) {
  if (kind == Kind::kOwner) {
    PutText(name, 0, kOwnerName);
  } else if (kind == Kind::kOwningGroup) {
    PutText(name, 0, kGroupName);
  } else if (kind == Kind::kEveryone) {
    PutText(name, 0, kEveryoneName);
  } else if (IsNumber(kind)) {
    Assume(AllDigits(name));
    g_number.are[g_number.numbers++] = NumberOf(kind);
  } else {
    Assume(name.empty() || !AllDigits(name));
    Assume(!Is(name, kOwnerName));
    Assume(!Is(name, kGroupName));
    Assume(!Is(name, kEveryoneName));
  }
}

// Makes the entry at `at` of `bytes`, any bytes, any one of `kind` with a name
// of `length`.
void PutEntry(std::span<char> bytes, size_t at, size_t length, Kind kind) {
  PutWord(bytes, at + kLengthAt, static_cast<uint32_t>(length));
  if (kind == Kind::kForLog) {
    uint32_t type = Any32("type");
    Assume(type != NFS4_ACE_ACCESS_ALLOWED_ACE_TYPE);
    Assume(type != NFS4_ACE_ACCESS_DENIED_ACE_TYPE);
    PutWord(bytes, at + kTypeAt, type);
    return;
  }
  PutWord(bytes, at + kTypeAt,
          Either("allows") ? NFS4_ACE_ACCESS_ALLOWED_ACE_TYPE
                           : NFS4_ACE_ACCESS_DENIED_ACE_TYPE);
  uint32_t flags = Any32("flags");
  if (kind == Kind::kForChildren) {
    PutWord(bytes, at + kFlagsAt, flags | NFS4_ACE_INHERIT_ONLY_ACE);
    return;
  }
  flags &= ~uint32_t{NFS4_ACE_INHERIT_ONLY_ACE};
  if (kind == Kind::kGroup) flags |= NFS4_ACE_IDENTIFIER_GROUP;
  if (kind == Kind::kUser) flags &= ~uint32_t{NFS4_ACE_IDENTIFIER_GROUP};
  PutWord(bytes, at + kFlagsAt, flags);
  PutName(bytes.subspan(at + kEntryHead, length), kind);
}

struct Entry {
  size_t length = 0;
  Kind kind = Kind::kForLog;
};

struct Case {
  size_t size = 0;
  size_t count = 0;      // what the list says, if not `more`
  bool more = false;     // it says more than there is room for
  bool cut = false;      // the entry after them says a longer name than is left
  bool for_log = false;  // the first entry, not one of `of`, is
  size_t entries = 0;    // how many of `of` there are
  std::array<Entry, kMostEntries> of = {};
};

// How many bytes of a name, to a whole word, there is room for in an entry at
// `at`.
size_t Room(size_t size, size_t at) {
  return (size - at - kEntryHead) / kWord * kWord;
}

void Prove(const Case &c) {
  // The cases are shared out among PARTS runs.
  static size_t cases = 0;
  if (cases++ % PARTS != PART) return;
  g_number = {};
  std::unique_ptr<char[]> memory(new char[c.size]);
  std::span<char> bytes = SpanOf(memory.get(), c.size);
  CrucibleHavocMemory(bytes.data(), bytes.size());
  if (c.size >= kWord) {
    uint32_t count = static_cast<uint32_t>(c.count);
    if (c.more) {
      count = Any32("count");
      Assume(count > (c.size - kWord) / kEntryHead);
    }
    PutWord(bytes, 0, count);
  }
  if (c.for_log) {
    PutWord(bytes, kWord + kTypeAt, NFS4_ACE_SYSTEM_AUDIT_ACE_TYPE);
  }
  size_t at = kWord;
  for (size_t i = 0; i < c.entries; ++i) {
    PutEntry(bytes, at, c.of[i].length, c.of[i].kind);
    at += kEntryHead + Padded(c.of[i].length);
  }
  if (c.cut) {
    uint32_t length = Any32("length");
    Assume(length > Room(c.size, at));
#ifdef CUT_LENGTH
    length = CUT_LENGTH;
#endif
    PutWord(bytes, at + kLengthAt, length);
  }
  absl::StatusOr<std::string> posix = PosixAclOf(bytes, Either("directory"));
  bool whole = c.size >= kWord && !c.more && c.entries == c.count;
  Check(posix.ok() == whole, "whole");
#ifdef VACUITY_ACCEPT
  Check(!posix.ok(), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(posix.ok(), "vacuity-refuse");
#endif
}

// Every case that begins as `begun`, whose entries end at `at`. (It is copied
// here: crux hands a struct over without a copy.)
// NOLINTNEXTLINE(misc-no-recursion): as deep as there are entries.
[[maybe_unused]] void ProveFrom(const Case &begun, size_t at) {
  Case c = begun;
  bool all = !c.more && c.entries == c.count;
  if (all || c.size - at < kEntryHead) {
    Prove(c);
    return;
  }
  Case cut = c;
  cut.cut = true;
  Prove(cut);
  Entry &entry = c.of[c.entries++];
  for (size_t length = 0; length <= Room(c.size, at); ++length) {
    for (Kind kind : kKinds) {
      if (!MayHaveLength(kind, length)) continue;
      entry = {.length = length, .kind = kind};
      ProveFrom(c, at + kEntryHead + Padded(length));
    }
  }
}

#ifdef SIZE
// One case, for a planted mistake: one entry whose name, said to be of
// CUT_LENGTH, is cut off, or whose head is: then it is one for the log, as crux
// takes too long over a name of any length, which that would be.
void ProveAll() {
  constexpr bool kHasHead = SIZE >= kWord + kEntryHead;
  Prove({.size = SIZE, .count = 1, .cut = kHasHead, .for_log = !kHasHead});
}
#else
void ProveAll() {
  for (size_t size = 0; size <= kMostBytes; ++size) {
    if (size < kWord) {
      Prove({.size = size});
      continue;
    }
    for (size_t count = 0; count <= (size - kWord) / kEntryHead; ++count) {
      ProveFrom({.size = size, .count = count}, kWord);
    }
    ProveFrom({.size = size, .more = true}, kWord);
  }
}
#endif

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::ProveAll();
  return 0;
}
