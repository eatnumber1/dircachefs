// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_SETID_DIFF_H_
#define TEST_QEMU_GUEST_SETID_DIFF_H_

// The differential setid harness of 17.2f (docs/plan/phases/
// 17-xfstests-subset.md, "17.2f Setuid and setgid, every case, against
// native"): every case of its cross product, by every caller, on every file
// state, held or not, with or without security.capability, warm or cold,
// runs once on a directory of the backing file system itself and once
// through the dcfs mount, and the two answers must be the same one. Native
// is the oracle: nothing here expects a mode by hand. After each case the
// mode, owner, group and every xattr of the native file, of what the mount
// answers for, and of the backing file itself must all agree, and the
// operation's exit status must be the same on both sides.
//
// A difference is either a row of the divergence table below -- an approved
// price, pinned to its exact results, where a changed divergence fails as
// well as a vanished one -- or a finding, which enters the table with the
// reason "finding, F???" until the orchestrator issues its row id.
//
// The case registry, the check names and the tests live in setid_diff.cc; an
// operation family adds its cells to the registry there and its selector
// source (setid_diff_<op>.cc).
// The types here are what a case is made of and what the tests run.

#include <sys/types.h>

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {

// Who performs the operation, and on a file owned by whom. The users are
// guest.h's: bob (1001) is outside group 2000, alice (1000) is in it. The
// callers are the ones testutil's runas, dropcap, userns and runascap make,
// plus kUserNsMapped.
enum class SetidCallerKind {
  kOwner,     // bob, the file's owner (uid 1001), outside its group
  kOther,     // bob, not the owner, outside its group
  kMember,    // alice, not the owner, in its group
  kRoot,      // root, every capability
  kNoFsetid,  // root without CAP_FSETID, as testutil dropcap 4 leaves a program
  kUserNs,    // the root of a user namespace mapping only uid and gid 0
  // The root of a user namespace mapping uid 0 and gids 0 and 2000: it holds
  // CAP_FSETID over files of root and group 2000 in its own namespace though
  // not in the init one (the file's ids are mapped there).
  kUserNsMapped,
  kFsetid,  // bob holding CAP_FSETID, as testutil runascap 4 leaves a program
  kCapChown,
};

// The name a case logs for its caller.
std::string_view SetidCallerName(SetidCallerKind kind);

// What InChild takes as `as` for the callers that are one credential switch
// away. The others arrange themselves inside the child (kNoFsetid with
// prctl and a capset, kFsetid with a setresuid that keeps the saved id at 0
// and a capset, kUserNs and kUserNsMapped by unshare), so nullopt.
std::optional<Identity> SetidCallerIdentity(SetidCallerKind kind);

// The uid of the files this caller's cases act on by default: bob's own for
// kOwner, root's for every other caller. Their group is kSharedGroup. A
// case's file_uid overrides it.
uid_t SetidCallerFileUid(SetidCallerKind kind);

// One operation of the cross product; a new one is added here, to the
// registry in setid_diff.cc, as a selector source, to _SETID_DIFF_OPS in
// test/qemu/BUILD.bazel and to the new library's line in
// dcfs/backing_syscalls_users.txt: the rest of a case (the caller, the file
// state, the hold, the file capability, the chmod-while-held setup and the
// cache) is the rest of SetidCaseSpec, and a new operation reuses their
// product.
enum class SetidOpKind {
  kWrite,          // open(O_WRONLY | O_APPEND) and write "x\n"
  kFallocate,      // fallocate(2) mode 0 on the first 4096 bytes
  kPunchHole,      // FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE
  kZeroRange,      // FALLOC_FL_ZERO_RANGE | FALLOC_FL_KEEP_SIZE
  kCopyFileRange,  // copy_file_range(2) of a source file into the target
  kTruncate,       // truncate(2) to 4 bytes
  kOTrunc,         // open(O_WRONLY | O_TRUNC) and close
  kChown,          // lchown(path, -1, -1), the caller's
  // setxattr(2) of system.posix_acl_access to the minimal ACL u::rw,g::rw,o::rw
  // (setid_diff.cc's SetAclOutcome)
  kSetAcl,
};

// Each operation target links exactly one selector implementation.
SetidOpKind SetidSelectedOperation();

// The name a case logs for its operation.
std::string_view SetidOpName(SetidOpKind op);

// What root holds open in the guest while the caller's operation runs.
enum class SetidHeldKind {
  kNone,   // nothing
  kRead,   // the file, open read-only
  kWrite,  // the file, open for writing
};

// What root does to the file before the caller's operation.
enum class SetidSetupKind {
  kPlain,  // nothing: the file is made in its mode
  // The file is made 0666; root opens it for writing and chmods it to the
  // case's mode, so the backing file and the passthrough were set up while
  // the file had no setid bits. A kChmodWhileHeld case's hold is this one,
  // so its held is always kWrite.
  kChmodWhileHeld,
  // Root writes the file after its mode is set and before security.capability
  // is. With killpriv_v2 the superblock is SB_NOSEC (process_init_reply,
  // fs/fuse/inode.c) and a write that finds nothing to remove marks a file
  // with no setuid or setgid bit S_NOSEC (file_remove_privs_flags,
  // fs/inode.c; inode_has_no_xattr, include/linux/fs.h; Linux v7.3-rc7).
  // Setting a security.* xattr clears it (__vfs_setxattr_noperm,
  // fs/xattr.c), and the next write must still remove the capability. Only
  // a case with no setid bit reaches the capability with the flag set.
  kWriteBeforeCapability,
};

// Whether the case runs on a file the cache holds as the setup left it
// (kWarm), or on a file of its own, made beside the warm one before
// DropCachesQuiesced, whose operation runs after the drop (kCold).
enum class SetidCacheKind { kWarm, kCold };

// One case of the cross product: the axes are orthogonal, so a later slice
// adds an operation (or a caller, or a file state) without touching the
// others. `base` is the check name the instance logs, a credentials.sh
// check's name where one ports the case, else derived from the axes; the
// cold instance of the same cell logs base with "-cold-cache" appended, the
// way credentials.sh names its cold checks. `aliases` are further check
// names the instance answers (the checks of credentials.sh's setgid block a
// cell subsumes). `file_uid` overrides SetidCallerFileUid(caller) for a case
// whose file belongs to someone else.
struct SetidCaseSpec {
  std::string base;
  std::vector<std::string> aliases;
  SetidCallerKind caller;
  SetidOpKind op;
  mode_t mode;  // the file's mode; for kChmodWhileHeld the chmod's target
  SetidHeldKind held;
  // Root sets security.capability on the file first. This is a property of
  // the file, not of the caller: whether the caller holds CAP_FSETID is the
  // caller's kind alone (kRoot, kNoFsetid, kFsetid), never a second axis.
  bool file_capability;
  SetidSetupKind setup;
  SetidCacheKind cache;
  std::optional<uid_t> file_uid;  // nullopt: SetidCallerFileUid(caller)
  // The uid a kChown changes to; nullopt passes (uid_t)-1, leaving it alone.
  std::optional<uid_t> chown_uid;
};

// The uid of the case's file: its file_uid, or SetidCallerFileUid(caller) where
// the case does not name one.
uid_t SetidCaseFileUid(const SetidCaseSpec &spec);

// The cases this build runs: the product of the axes, minus the
// combinations that make no sense (each exclusion is listed in the
// registry with its reason), plus the cells individual credentials.sh rows
// pin beyond it.
const std::vector<SetidCaseSpec> &AllSetidCases();

// The state of one file: the owner, the group, the mode bits, and every
// xattr as "name=value" with the value in hex, sorted.
struct SetidFileState {
  uid_t uid;
  gid_t gid;
  mode_t mode;
  std::vector<std::string> xattrs;
};

absl::StatusOr<SetidFileState> SetidReadState(std::string_view path);

// "0:2000 4666 -", or with xattrs "0:2000 4666 security.capability=0002...".
std::string SetidStateText(const SetidFileState &state);

// A known difference: every case whose name matches `pattern` ends exactly
// this way, natively and through dcfs, and only so.
struct SetidDivergence {
  std::string_view pattern;  // a glob over the case name, * and ?
  std::string_view native;   // the exact native result
  std::string_view dcfs;     // the exact dcfs result, mount and backing file
  std::string_view reason;
  // russ's ruling that approved the price (its date and his words), or the
  // follow-up row asking him: dcfs may not differ from the native twin
  // without one (docs/rules/design/fuse-op-keeps-backing-contract.md).
  std::string_view approval;
};

// The selector source's rows, which carry the rows of its own operation
// alone: its cases are the only names those patterns can match, so a build
// that runs another operation would hold rows no case of its can exercise.
std::span<const SetidDivergence> SetidOperationDivergences();

// The table's rows for the operations this build runs.
const std::vector<SetidDivergence> &SetidDivergences();

// Whether `name` matches `pattern` (a glob with * and ?).
bool SetidNameMatches(std::string_view pattern, std::string_view name);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_SETID_DIFF_H_
