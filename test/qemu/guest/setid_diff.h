// SPDX-License-Identifier: MIT
#ifndef TEST_QEMU_GUEST_SETID_DIFF_H_
#define TEST_QEMU_GUEST_SETID_DIFF_H_

// The differential setid harness: every operation of the setid cross
// product (docs/plan/phases/17-xfstests-subset.md, the setid step), by
// every caller, on every file state, held or not, warm or cold, runs once
// on a directory of the backing file system itself and once through the
// dcfs mount, and the two answers must be the same one. Native is the
// oracle: nothing here expects a mode by hand. After each case the mode,
// owner, group and every xattr of the native file, of what the mount
// answers for, and of the backing file itself must all agree, and the
// operation's exit status must be the same on both sides.
//
// A difference is either a row of the divergence table below -- an approved
// price, pinned to its exact results, where a changed divergence fails as
// well as a vanished one -- or a finding, which enters the table with the
// reason "finding, F???" until the orchestrator issues its row id.
//
// The case registry, the phases and the tests live in setid_diff.cc; a
// slice adds its operation family to the registry there and nothing else.
// The types here are what a case is made of and what the phases run.

#include <sys/types.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "test/qemu/guest/guest.h"

namespace dcfs::setid_diff {

// Who performs the operation, and on a file owned by whom. The users are
// guest.h's: bob (1001) is outside group 2000, alice (1000) is in it. The
// callers testutil's runas, dropcap, userns and runascap give
// credentials.sh, in the same order.
enum class CallerKind {
  kOwner,     // bob, the file's owner (uid 1001), outside its group
  kOther,     // bob, not the owner, outside its group
  kMember,    // alice, not the owner, in its group
  kRoot,      // root, every capability
  kNoFsetid,  // root without CAP_FSETID, as testutil dropcap 4 leaves a program
  kUserNs,    // the root of a user namespace mapping only uid and gid 0
  kFsetid,    // bob holding CAP_FSETID, as testutil runascap 4 leaves a program
};

// The name a case logs for its caller.
std::string_view CallerName(CallerKind kind);

// What InChild takes as `as` for the callers that are one credential switch
// away. The others arrange themselves inside the child (kNoFsetid with
// prctl and a capset, kFsetid with a setresuid that keeps the saved id at 0
// and a capset, kUserNs by unshare), so nullopt.
std::optional<Identity> CallerIdentity(CallerKind kind);

// The uid of the files this caller's cases act on: bob's own for kOwner,
// root's for every other caller. Their group is kSharedGroup.
uid_t CallerFileUid(CallerKind kind);

// One operation of the cross product. The write family is the first; a
// later slice adds its family here and to the registry in setid_diff.cc.
enum class OpKind {
  kWrite,  // open(O_WRONLY | O_APPEND) and write "x\n"
  kHeld,   // kWrite while root holds the file open read-only
  kCapWrite,  // root sets security.capability, then kWrite
  kCapHeld,   // kCapWrite while root holds the file open read-only
  kChmodHeld,  // root holds the file open for writing and chmods it to the
               // case's mode (the file is created 0666), then the caller's
               // kWrite: a file whose backing file and passthrough were set
               // up while it was 0666
  kCapChmodHeld,  // kChmodHeld, with security.capability set after the chmod
};

std::string_view OpName(OpKind op);

// One cell of the cross product. `base` is the check name its instances
// log (with "-cold-cache" and "-restat" for the cold and restat ones); a
// cell that a credentials.sh row pins carries that row's check name, the
// rest name themselves by mode, caller and operation. `warm_aliases` and
// `cold_aliases` are further check names the instance covers, for the
// checks of credentials.sh's setgid block that a cell subsumes. `file_uid`
// overrides CallerFileUid for the one case whose file is bob's own.
struct CaseSpec {
  std::string base;
  std::vector<std::string> warm_aliases;
  std::vector<std::string> cold_aliases;
  CallerKind caller;
  OpKind op;
  mode_t mode;    // the file's mode; for the chmod-held ops the chmod's target
  uid_t file_uid;  // 0 for CallerFileUid(caller)
};

// The cases this build runs: the product of callers, file states and
// operations of the harness's families, plus the cells individual
// credentials.sh rows pin beyond it.
const std::vector<CaseSpec> &AllCases();

// The state of one file: the owner, the group, the mode bits, and every
// xattr as "name=value" with the value in hex, sorted.
struct FileState {
  uid_t uid;
  gid_t gid;
  mode_t mode;
  std::vector<std::string> xattrs;
};

absl::StatusOr<FileState> ReadState(std::string_view path);

// "0:2000 4666 -", or with xattrs "0:2000 4666 security.capability=0002...".
std::string StateText(const FileState &state);

// A known difference: every case whose name matches `pattern` ends exactly
// this way, natively and through dcfs, and only so.
struct Divergence {
  std::string_view pattern;  // a glob over the case name, * and ?
  std::string_view native;   // the exact native result
  std::string_view dcfs;     // the exact dcfs result, mount and backing file
  std::string_view reason;
  std::string_view approval;  // where the price was approved
};

// The table's rows for the operations this build runs.
const std::vector<Divergence> &Divergences();

// Whether `name` matches `pattern` (a glob with * and ?).
bool NameMatches(std::string_view pattern, std::string_view name);

}  // namespace dcfs::setid_diff

#endif  // TEST_QEMU_GUEST_SETID_DIFF_H_
