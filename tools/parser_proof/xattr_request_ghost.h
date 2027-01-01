// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of the calls of a whole SETXATTR or REMOVEXATTR
// (xattr_request_stubs.cc) keep for its harness: what is asked, what the
// backing filesystem has, what the cache's database says of it, and how far the
// request is.
#ifndef TOOLS_PARSER_PROOF_XATTR_REQUEST_GHOST_H_
#define TOOLS_PARSER_PROOF_XATTR_REQUEST_GHOST_H_

#include <sys/types.h>

#include <cstdint>
#include <string_view>

#include "absl/status/status.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/cache_invariant.h"
#include "tools/parser_proof/xattr_ghost.h"

namespace dcfs {

inline constexpr InodeId kRequestInode = 7;
// The descriptors on it: an open file's and a removed object's.
inline constexpr int kRequestOpenFd = 11;
inline constexpr int kRequestRemovedFd = 12;

inline constexpr uid_t kRequestCaller = 1000;

// The access ACL, whose set asks for the caller's CAP_FSETID.
inline constexpr std::string_view kAccessAcl = "system.posix_acl_access";

// Which value the database has: none, or the one that the backing filesystem
// had before the syscall or has after it. (Words, so that nothing is padding.)
enum class Known : uint64_t { kNo, kBefore, kAfter };

struct KnownOf {
  Known xattr = Known::kBefore;
  // The xattr that a change of this one changes too.
  Known other = Known::kBefore;
  Known attributes = Known::kBefore;
};

// The calls that can fail, each at most once in a request.
enum class Step : uint64_t {
  kNone,
  kGetAttr,
  kNoRow,
  kCaller,
  // The read of whose the object is, where its row does not say it.
  kReadOwner,
  kCapFsetid,
  kNamespacedCapFsetid,
  kStatRemoved,
  kPhase1,
  kSyscall,
  // The syscall says an error though it changed the xattr.
  kSyscallThatChanged,
  kReadBack,
  kStatx,
  kReadOther,
  kBegin,
  kRecord,
  kRecordAttributes,
  kRecordOther,
  kCommit,
  kDrop,
  kReply,
};
inline constexpr Step kLastStep = Step::kReply;

struct XattrRequestGhost {
  // What is asked. `other` is the xattr that changes with it, or empty. (No
  // std::optional: crux refuses to copy the bytes of an empty one.)
  bool remove = false;
  std::string_view name;
  std::string_view other;
  bool derived = false;
  std::string_view value;
  int flags = 0;

  // The world: the call that fails (and its errno), and the refresh after a
  // failed syscall too; whether a failed statement ends its transaction; and
  // what dcfs has of the object.
  Step failing = Step::kNone;
  int error = 0;
  bool refresh_fails = false;
  bool ends = false;
  bool open = false;
  bool removed = false;
  // Whether the owner of a removed object was read from it.
  bool ids_read = false;
  // A stub whose row is asked for.
  bool stub = false;
  bool owns = true;
  bool may_record_capability = true;
  bool cap_fsetid = false;
  bool namespaced_cap_fsetid = false;
  // What /proc shows of the caller: that it lacks CAP_SETFCAP, and that it is
  // in a chown of nobody new. Of either the removal of the capability is the
  // kernel's own, before a change that may yet be refused.
  bool lacks_cap_setfcap = false;
  bool in_a_chown = false;
  uint16_t mode = 0;
  uid_t owner = 0;
  gid_t group = 0;
  // Whether the row, whose attributes are marked unknown, has older ones, and
  // which.
  bool row_is_old = false;
  uint16_t old_mode = 0;
  uid_t old_owner = 0;
  gid_t old_group = 0;
  // Who asks, and whether with CAP_SYS_ADMIN.
  uid_t caller = kRequestCaller;
  bool admin = false;
  // What the backing filesystem has once it was changed.
  StoredXattr after;
  StoredXattr other_after;
  // Whether the change leaves either as it was: what was known of it is true
  // still.
  bool xattr_stays = false;
  bool other_stays = false;

  // What happened (`failed`: the step that fails was met).
  bool failed = false;
  KnownOf db;
  bool dirty = false;
  bool in_flight = false;
  int transactions = 0;
  bool ended = false;
  bool asked = false;
  bool succeeded = false;
  bool changed = false;
  bool dropped = false;
  bool refused = false;
  int replies = 0;
  int errnum = 0;

  // Whether the harness tells the rest of the object too (AnyRowsOf): as it is,
  // but for what `db` and the above say, and as a power cut may leave it.
  bool has_rows = false;
  ObjectState rows;
  ObjectState on_disk;
  // Whether what a power cut leaves says anything of either xattr.
  bool on_disk_says_xattr = false;
  bool on_disk_says_other = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern XattrRequestGhost g_request __asm__("proof_xattr_request");

// What a stop or a power cut may find at any moment: nothing in the database
// says other than what the backing filesystem has.
void CheckWhatIsKnownIsTrue();

// The object, with what the database says of it now.
ObjectState TheObject();
// Any state of its rows that has the invariant (cache_invariant.h) and what is
// told of the object: the request finds no other.
void AnyRowsOf(const ObjectState &object);
// After the syscall, which may have changed the object: no part of that is on
// the disk yet.
void SyscallReturned();
// A refresh records the attributes as they are: as current ones, unless the
// kernel may store to the object with no request or it has no link.
void RecordTheRefresh();
// The invariant, as the request leaves the object or a kill finds it, and what
// a power cut leaves.
void CheckTheInvariant();
// What is `noted` of a written file, for its last FORGET to compare with, has
// no store before it that the row does not owe.
void CheckWhatIsNoted(bool noted);

// Whether the call `step`, which is made now, fails.
bool Fails(Step step);
// Before each statement, of a row that a removed object does not have.
void CheckMayRun(InodeId id);
// `mutation`, under which a change is made, is one of the request's object, and
// has not ended: no other names it, and one that ended names nothing.
void CheckIsUnder(const Mutation &mutation);
// The errno of a call of the backing filesystem's.
inline absl::Status TheError() { return ErrnoToStatus(g_request.error, ""); }

// A failure of the database's: no errno.
inline constexpr absl::StatusCode kCannot = absl::StatusCode::kInternal;
inline absl::Status Cannot() { return {kCannot, ""}; }

// A status's code as it lies in memory (absl/status/status.h).
constexpr uintptr_t Inlined(absl::StatusCode code) {
  return (static_cast<uintptr_t>(code) << 2) + 1;
}

// absl::StatusOr<bool>, with a value also beside an error (as in
// xattr_record_stubs.cc).
struct RawBoolOr {
  RawBoolOr(uintptr_t code, bool holds) : status(code), value(holds ? 1 : 0) {}
  RawBoolOr(const RawBoolOr &) = delete;
  RawBoolOr &operator=(const RawBoolOr &) = delete;
  RawBoolOr(RawBoolOr &&) = delete;
  RawBoolOr &operator=(RawBoolOr &&) = delete;
  ~RawBoolOr() = default;
  uintptr_t status;
  uint64_t value;
};

// The number of a descriptor.
inline int NumberOf(const FileDescriptor &fd) {
  return *reinterpret_cast<const int *>(&fd);
}

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_XATTR_REQUEST_GHOST_H_
