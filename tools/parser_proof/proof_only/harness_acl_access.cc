// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whom the POSIX ACL lets in that dcfs makes of an NFSv4 one
// (dcfs/nfs4_acl.cc: PosixAclOf, as it is), for crux-llvm.
//
// Proved, for the empty list and every list of one to three entries, each about
// one of kKinds, of any type, flags and rights, for a file and for a directory,
// and for any user in any groups, for any of reading, writing and executing
// together:
// - whom the POSIX ACL lets in, as the kernel reads it (KernelLetsIn), the
//   server gives all the rights that this takes (ServerGives), whatever groups
//   they are in and whomever a name stands for;
// - the ACL has entries of the known tags only, and one for the others.
// With ANY_NUMBER, the same of an entry about a user or a group of any number
// of up to three digits, from 65530 to 65539 (nobody's 65534 among them), or
// from 4294967200 to 4294967299 (among them the largest of 32 bits, which is
// ACL_UNDEFINED_ID, no user's and no group's), before one about everyone.
//
// With SURE, what dcfs takes for sure of the server (ModeSaysAll,
// ServerSurelyLetsRead), of the same lists, for any mode of the object, older
// than its ACL or not, any owner of it, and any user but 0:
// - if the mode says all that the ACL does, whom the mode's bits let in, the
//   server gives all the rights that this takes;
// - if the server surely lets the user read, it gives them that right, whatever
//   groups they are in. They are the owner exactly if theirs is the owner's
//   number, but if that is one that the client shows for whom it cannot map:
//   then they are or are not;
// - the same of an object without an ACL, of which the server decides by the
//   mode.
//
// Not covered:
// - lists of more entries, and of three with one that decides nothing
//   (kNobody);
// - lists about more than two users or groups by number;
// - other numbers of four digits and more, such as 1000;
// - names that are no number, but for "+7" and numbers too large by up to four:
//   none at all, user@domain, and any of more than kLongestName bytes;
// - bytes that are no whole list: every list here is well formed, so a check of
//   a length that is missing would not be noticed;
// - one whom the ACL refuses and a capability lets in (CAP_DAC_OVERRIDE,
//   CAP_DAC_READ_SEARCH; fs/namei.c:generic_permission);
// - an object whose mode gives its group nothing: the kernel does not ask for
//   its ACL, and decides by the mode (row F3093; docs/design.md, "Who gets
//   in");
// - an object whose owner or group the client cannot map (IsUnmappedId): the
//   server knows whom it means, and the kernel takes them for one of the others
//   (row F3093). Here both take the same user for the owner. (What is said of
//   ServerSurelyLetsRead does cover such an owner.)
// - its owner, whom the kernel lets in by the mode, without the ACL. (Of the
//   ACL's entry for the owner the above is proved.)
// - that the server and the kernel take a user to be in the same groups, and a
//   number for the same user (dcfs/nfs4_acl.h, ServerSurelyLetsRead);
// - whom the ACL keeps out though the server would let them in, and of whom the
//   server would be sure though dcfs asks it;
// - user 0, who is root on the server too (nfs4_acl.h, PRECONDITION).

#include <linux/nfs4.h>
#include <linux/posix_acl.h>
#include <linux/posix_acl_xattr.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/nfs4_acl.h"
#include "tools/parser_proof/acl_common.h"

namespace dcfs {
namespace {

enum class Who {
  kOwner,
  kOwningGroup,
  kEveryone,
  kUser,
  kGroup,
  kName,    // no number: whom it stands for is not known
  kNobody,  // the entry decides nothing: for new children, or for the log
};

struct Kind {
  Who who = Who::kNobody;
  std::string_view name;
  uint32_t id = 0;
};

constexpr uint32_t kFirstId = 7;
[[maybe_unused]] constexpr auto kKinds = std::to_array<Kind>({
    {.who = Who::kOwner, .name = "OWNER@"},
    {.who = Who::kOwningGroup, .name = "GROUP@"},
    {.who = Who::kEveryone, .name = "EVERYONE@"},
    {.who = Who::kUser, .name = "7", .id = kFirstId},
    {.who = Who::kUser, .name = "8", .id = 8},
    {.who = Who::kGroup, .name = "7", .id = kFirstId},
    {.who = Who::kGroup, .name = "8", .id = 8},
    {.who = Who::kName, .name = "+7"},
    {.who = Who::kNobody, .name = "EVERYONE@"},
});

constexpr size_t kLongestName = 12;

// An entry of the server's list.
struct Ace {
  Who who = Who::kNobody;
  uint32_t id = 0;
  std::array<char, kLongestName> name = {};
  size_t length = 0;
  uint32_t type = Any32("type");
  uint32_t flags = Any32("flags");
  uint32_t rights = Any32("rights");

  explicit Ace(const Kind &kind)
      : who(kind.who), id(kind.id), length(kind.name.size()) {
    PutText(name, 0, kind.name);
    bool decides = (type == NFS4_ACE_ACCESS_ALLOWED_ACE_TYPE ||
                    type == NFS4_ACE_ACCESS_DENIED_ACE_TYPE) &&
                   (flags & NFS4_ACE_INHERIT_ONLY_ACE) == 0;
    Assume(decides == (who != Who::kNobody));
    if (who == Who::kUser || who == Who::kGroup) {
      bool group = (flags & NFS4_ACE_IDENTIFIER_GROUP) != 0;
      Assume(group == (who == Who::kGroup));
    }
#ifdef NAMES_ARE_USERS
    // For a planted mistake that takes a name for a number: crux takes too long
    // over an entry of which it does not know whether it is about a group.
    Assume(who != Who::kName || (flags & NFS4_ACE_IDENTIFIER_GROUP) == 0);
#endif
  }

  // Makes the entry's name any number that begins with `known`, digits, and has
  // `digits` more, and that may be a user's or a group's or not, as `is_id`
  // says: it is below ACL_UNDEFINED_ID, the largest of 32 bits.
  [[maybe_unused]] void NameAnyNumber(std::string_view known, size_t digits,
                                      bool is_id) {
    constexpr unsigned kTen = 10;
    uint64_t number = 0;
    length = known.size() + digits;
    PutText(name, 0, known);
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
    for (size_t i = 0; i < length; ++i) {
      if (i >= known.size()) {
        name[i] = static_cast<char>(CrucibleInt8("digit"));
      }
      Assume(name[i] >= '0');
      Assume(name[i] <= '9');
      number = (number * kTen) + static_cast<uint64_t>(name[i] - '0');
    }
    id = static_cast<uint32_t>(number);
    Assume((number < std::numeric_limits<uint32_t>::max()) == is_id);
    if (!is_id) who = Who::kName;
  }
};

// One who asks: any user, in any groups, whom any of the names stands for.
struct Asker {
  uint32_t uid = Any32("uid");
  bool owner = Either("is-owner");
  bool in_owning_group = Either("in-owning-group");
  uint32_t first_group = kFirstId;
  bool in_first_group = Either("in-first-group");
  bool in_another = Either("in-another");

  bool InGroup(uint32_t gid) const {
    return gid == first_group ? in_first_group : in_another;
  }

  bool IsMeantBy(const Ace &ace) const {
    switch (ace.who) {
      case Who::kOwner:
        return owner;
      case Who::kOwningGroup:
        return in_owning_group;
      case Who::kEveryone:
        return true;
      case Who::kUser:
        return ace.id == uid;
      case Who::kGroup:
        return InGroup(ace.id);
      case Who::kName:
        // Each time anew: the same name twice is one that stands for two.
        return Either("called");
      case Who::kNobody:
        return false;
    }
  }
};

// The rights that a server gives `asker` (RFC 7530, 6.2.1): of the entries
// about them the first that has a right decides it, and none gives none.
uint32_t ServerGives(std::span<const Ace> aces, const Asker &asker) {
  uint32_t allowed = 0;
  uint32_t denied = 0;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (const Ace &ace : aces) {
    uint32_t undecided = ace.rights & ~(allowed | denied);
    if (!asker.IsMeantBy(ace)) undecided = 0;
    bool allows = ace.type == NFS4_ACE_ACCESS_ALLOWED_ACE_TYPE;
    allowed |= allows ? undecided : 0;
    denied |= allows ? 0 : undecided;
  }
  return allowed;
}

// The rights that `want` (ACL_READ and so on) takes of an NFSv4 list.
uint32_t RightsFor(uint32_t want, bool directory) {
  uint32_t rights = 0;
  if ((want & ACL_READ) != 0) rights |= NFS4_ACE_READ_DATA;
  if ((want & ACL_WRITE) != 0) {
    rights |= NFS4_ACE_WRITE_DATA | NFS4_ACE_APPEND_DATA;
    if (directory) rights |= NFS4_ACE_DELETE_CHILD;
  }
  if ((want & ACL_EXECUTE) != 0) rights |= NFS4_ACE_EXECUTE;
  return rights;
}

uint32_t LittleEndian(std::string_view bytes, size_t at, size_t size) {
  constexpr unsigned kByte = 8;
  uint32_t value = 0;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = size; i > 0; --i) {
    value = value << kByte | static_cast<uint8_t>(bytes[at + i - 1]);
  }
  return value;
}

struct PosixEntry {
  uint32_t tag = 0;
  uint32_t permissions = 0;
  uint32_t id = 0;

  bool Has(uint32_t want) const { return (permissions & want) == want; }
};

// The value of system.posix_acl_access, as the kernel reads it.
class PosixList {
 public:
  explicit PosixList(std::string_view value) : value_(value) {
    Check(value.size() >= kHead && (value.size() - kHead) % kEntry == 0,
          "size");
    Check(LittleEndian(value, 0, kHead) == POSIX_ACL_XATTR_VERSION, "version");
  }
  size_t size() const { return (value_.size() - kHead) / kEntry; }
  PosixEntry operator[](size_t i) const {
    constexpr size_t kHalf = 2;
    size_t at = kHead + (i * kEntry);
    return {.tag = LittleEndian(value_, at, kHalf),
            .permissions = LittleEndian(value_, at + kHalf, kHalf),
            .id = LittleEndian(value_, at + (2 * kHalf), sizeof(uint32_t))};
  }

 private:
  static constexpr size_t kHead = sizeof(struct posix_acl_xattr_header);
  static constexpr size_t kEntry = sizeof(struct posix_acl_xattr_entry);
  std::string_view value_;
};

// What fs/posix_acl.c:posix_acl_permission does at its label `mask` for the
// entry at `i` (Linux v6.12 and v6.18).
bool PassesTheMask(const PosixList &list, size_t i, uint32_t want) {
  PosixEntry entry = list[i];
  for (size_t at = i + 1; at < list.size(); ++at) {
    PosixEntry mask = list[at];
    if (mask.tag == ACL_MASK) return entry.Has(want) && mask.Has(want);
  }
  return entry.Has(want);
}

bool IsKnown(uint32_t tag) {
  constexpr auto kTags = std::to_array<uint32_t>(
      {ACL_USER_OBJ, ACL_USER, ACL_GROUP_OBJ, ACL_GROUP, ACL_MASK, ACL_OTHER});
  bool known = false;
  for (uint32_t one : kTags) known |= tag == one;
  return known;
}

bool IsOfAGroupOf(const Asker &asker, const PosixEntry &entry) {
  if (entry.tag == ACL_GROUP_OBJ) return asker.in_owning_group;
  return entry.tag == ACL_GROUP && asker.InGroup(entry.id);
}

// fs/posix_acl.c:posix_acl_permission, Linux v6.12 and v6.18.
bool KernelLetsIn(const PosixList &list, const Asker &asker, uint32_t want) {
  bool found = false;
  for (size_t i = 0; i < list.size(); ++i) {
    PosixEntry entry = list[i];
    Check(IsKnown(entry.tag), "tag");
    if (entry.tag == ACL_USER_OBJ && asker.owner) return entry.Has(want);
    if (entry.tag == ACL_USER && asker.uid == entry.id) {
      return PassesTheMask(list, i, want);
    }
    if (IsOfAGroupOf(asker, entry)) {
      found = true;
      if (entry.Has(want)) return PassesTheMask(list, i, want);
    }
    if (entry.tag == ACL_OTHER) return !found && entry.Has(want);
  }
  Check(false, "no-entry-for-the-others");
  return false;
}

// Whether the bits of `mode` let `asker` do `want`, where no ACL is asked.
bool ModeLetsIn(uint32_t mode, const Asker &asker, uint32_t want) {
  constexpr unsigned kOwnerShift = 6;
  constexpr unsigned kGroupShift = 3;
  uint32_t of_others = mode;
  uint32_t of_group = mode >> kGroupShift;
  uint32_t bits = asker.in_owning_group ? of_group : of_others;
  if (asker.owner) bits = mode >> kOwnerShift;
  return (bits & want) == want;
}

// The owner's number, of whom `asker` is one or not, as the client shows it.
uint32_t OwnerShownTo(const Asker &asker) {
  constexpr uint32_t kNobody = 65534;
  constexpr uint32_t kMinusTwo = 0xfffffffe;
  uint32_t owner = Any32("owner");
  bool mapped = owner != kNobody && owner != kMinusTwo;
  Assume(!mapped || asker.owner == (asker.uid == owner));
  return owner;
}

uint32_t AnyWant() {
  constexpr uint32_t kAll = ACL_READ | ACL_WRITE | ACL_EXECUTE;
  uint32_t want = Any32("want");
  Assume(want != 0 && (want & ~kAll) == 0);
  return want;
}

// What dcfs takes for sure by `posix`, against `aces`, of which it was made.
[[maybe_unused]] void CheckSure(std::span<const Ace> aces,
                                std::string_view posix, bool directory) {
  Asker asker;
  Assume(asker.uid != 0);
  uint32_t owner = OwnerShownTo(asker);
  uint32_t mode = Any32("mode");
  uint32_t given = ServerGives(aces, asker);

  uint32_t want = AnyWant();
  uint32_t needed = RightsFor(want, directory);
  bool lets_in = ModeSaysAll(posix, mode) && ModeLetsIn(mode, asker, want);
  Check(!lets_in || (given & needed) == needed, "let-in-by-the-mode");

  bool sure = ServerSurelyLetsRead(asker.uid, owner, mode, posix);
  Check(!sure || (given & NFS4_ACE_READ_DATA) != 0, "not-sure");
  bool sure_by_mode = ServerSurelyLetsRead(asker.uid, owner, mode, "");
  Check(!sure_by_mode || ModeLetsIn(mode, asker, ACL_READ),
        "not-sure-by-the-mode");
#ifdef VACUITY_ACCEPT
  Check(!sure, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(sure, "vacuity-refuse");
#endif
}

// `posix` against `aces`, of which it was made.
[[maybe_unused]] void CheckAccess(std::span<const Ace> aces,
                                  std::string_view posix, bool directory) {
  Asker asker;
#ifdef ANY_NUMBER
  asker.first_group = aces[0].id;
#endif
  uint32_t want = AnyWant();
  uint32_t needed = RightsFor(want, directory);
  bool lets_in = KernelLetsIn(PosixList(posix), asker, want);
  bool gives = (ServerGives(aces, asker) & needed) == needed;
  Check(!lets_in || gives, "let-in");
#ifdef VACUITY_ACCEPT
  Check(!lets_in, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(lets_in, "vacuity-refuse");
#endif
}

template <size_t kEntries>
void Prove(const std::array<Ace, kEntries> &aces) {
  constexpr size_t kMostBytes =
      kWord + (kEntries * (kEntryHead + kLongestName));
  std::array<char, kMostBytes> bytes = {};
  PutWord(bytes, 0, kEntries);
  size_t size = kWord;
  for (const Ace &ace : aces) {
    PutWord(bytes, size + kTypeAt, ace.type);
    PutWord(bytes, size + kFlagsAt, ace.flags);
    PutWord(bytes, size + kRightsAt, ace.rights);
    PutWord(bytes, size + kLengthAt, static_cast<uint32_t>(ace.length));
    PutText(bytes, size + kEntryHead, {ace.name.data(), ace.length});
    size += kEntryHead + Padded(ace.length);
  }
  bool directory = Either("directory");
  absl::StatusOr<std::string> posix =
      PosixAclOf(std::span<const char>(bytes).first(size), directory);
  Check(posix.ok(), "refused");
#ifdef SURE
  if (posix.ok()) CheckSure(aces, *posix, directory);
#else
  if (posix.ok()) CheckAccess(aces, *posix, directory);
#endif
}

// The cases are shared out among PARTS runs.
[[maybe_unused]] bool IsMine() {
  static size_t cases = 0;
  return cases++ % PARTS == PART;
}

#ifdef SECOND
void ProveAll() { Prove<2>({Ace(kKinds[FIRST]), Ace(kKinds[SECOND])}); }
#elif defined(FIRST)
void ProveAll() { Prove<1>({Ace(kKinds[FIRST])}); }
#elif defined(ANY_NUMBER)
struct Number {
  std::string_view known;
  size_t digits = 0;
  bool is_id = true;
};
// (In tens and ones near ACL_UNDEFINED_ID: crux takes minutes and 20 GB over
// whether any of the hundred numbers is that one.)
constexpr auto kNumbers = std::to_array<Number>({
    {.known = "", .digits = 1},
    {.known = "", .digits = 2},
    {.known = "", .digits = 3},
    {.known = "6553", .digits = 1},
    {.known = "429496720", .digits = 1},
    {.known = "429496721", .digits = 1},
    {.known = "429496722", .digits = 1},
    {.known = "429496723", .digits = 1},
    {.known = "429496724", .digits = 1},
    {.known = "429496725", .digits = 1},
    {.known = "429496726", .digits = 1},
    {.known = "429496727", .digits = 1},
    {.known = "429496728", .digits = 1},
    {.known = "4294967290"},
    {.known = "4294967291"},
    {.known = "4294967292"},
    {.known = "4294967293"},
    {.known = "4294967294"},
    {.known = "4294967295", .is_id = false},
    {.known = "4294967296", .is_id = false},
    {.known = "4294967297", .is_id = false},
    {.known = "4294967298", .is_id = false},
    {.known = "4294967299", .is_id = false},
});

void ProveAll() {
  for (const Number &any : kNumbers) {
    for (Who who : {Who::kUser, Who::kGroup}) {
      if (!IsMine()) continue;
      Ace number({.who = who, .name = ""});
      number.NameAnyNumber(any.known, any.digits, any.is_id);
      Prove<2>({number, Ace({.who = Who::kEveryone, .name = "EVERYONE@"})});
    }
  }
}
#else
// Those of three that begin with `a` and `b`. (An entry that decides nothing is
// tried in shorter lists only.)
void ProveThree(const Kind &a, const Kind &b) {
  if (a.who == Who::kNobody || b.who == Who::kNobody) return;
  for (const Kind &c : kKinds) {
    if (c.who == Who::kNobody || !IsMine()) continue;
    Prove(std::array{Ace(a), Ace(b), Ace(c)});
  }
}

void ProveAll() {
  if (IsMine()) Prove<0>({});
  for (const Kind &a : kKinds) {
    if (IsMine()) Prove<1>({Ace(a)});
    for (const Kind &b : kKinds) {
      if (IsMine()) Prove<2>({Ace(a), Ace(b)});
      ProveThree(a, b);
    }
  }
}
#endif

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::ProveAll();
  return 0;
}
