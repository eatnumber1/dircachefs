// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Phase 3's record of an xattr that a mutation changed (dcfs/backing.cc:
// RecordPhase3Xattr, as it is), for crux-llvm, over the stubs of the cache's
// records (xattr_record_stubs.cc).
//
// Proved, for the capability, a derived name and any other, a value or none, a
// mutation that owns the inode or not, a file that a dead mount may write or
// not, and a capability that may be recorded or not:
// - the xattr is recorded, as what was read back, exactly where the mutation
//   owns the inode, no dead mount may write it, the name is not a derived one,
//   and a capability may be recorded: everywhere else phase 1's unknown record
//   stays;
// - the answer is OK or an error as the record's own is.
//
// Not covered: when a mutation owns an inode, and a capability may be recorded
// (metadata_cache.cc: Mutation::Owns, MayRecordCapability); which error the
// answer is; values and names of other lengths (kLong).

#include <optional>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "dcfs/backing.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_change_ghost.h"
#include "tools/parser_proof/xattr_context.h"
#include "tools/parser_proof/xattr_ghost.h"
#include "tools/parser_proof/xattr_record_ghost.h"

namespace dcfs {
namespace {

enum class Name { kCapability, kDerived, kOther };

struct Case {
  Name name = Name::kOther;
  bool gone = false;
  bool dead = false;
  Recording record = Recording::kMade;
};

ShortBytes NameOf(Name name) {
  if (name == Name::kCapability) return KnownName(kCapabilityXattr);
  if (name == Name::kDerived) return KnownName("system.nfs4_acl");
  return AnyLongName(kLong);
}

void CheckMade() {
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
  const StoredXattr &stored = g_xattr.xattrs[0];
  const StoredXattr &made = g_xattr_record.recorded[0];
  Check(made.name.view() == stored.name.view(), "recorded-another");
  Check(made.gone == stored.gone, "recorded-as-read");
  Check(made.value.view() == stored.value.view(), "recorded-as-read");
}

void ProveRecord(const Case &c) {
  g_xattr = {};
  g_xattr.xattrs[0] = {.name = NameOf(c.name),
                       .value = AnyLongValue(c.gone ? 0 : kLong),
                       .gone = c.gone ? 1U : 0U};
  g_xattr_record = {};
  g_xattr_record.fill = c.record;
  g_xattr_record.owns = Either("owns");
  g_xattr_record.may_record_capability = Either("may-record-capability");
  const StoredXattr &stored = g_xattr.xattrs[0];
  XattrContext ctx;
  ctx.get().filesystem.derived_xattrs = "system.nfs4_";
  if (c.dead) ctx.get().dead_held.insert(kXattrInode);
  Storage<Mutation> mutation;
  std::optional<std::string> value;
  if (!c.gone) value = std::string(stored.value.view());

  absl::Status status = RecordPhase3Xattr(
      ctx.get(), mutation.value, kXattrInode, stored.name.view(), value);

  bool may =
      g_xattr_record.owns && !c.dead && c.name != Name::kDerived &&
      (c.name != Name::kCapability || g_xattr_record.may_record_capability);
  Check(g_xattr_record.asked == (may ? 1 : 0), "recorded-where-it-may");
  bool fails = may && c.record == Recording::kFailed;
  Check(status.ok() == !fails, "answer");
#ifdef VACUITY_REFUSE
  Check(status.ok(), "vacuity-refuse");
#endif
  if (may && !fails) CheckMade();
}

void Prove() {
  for (Name name : {Name::kCapability, Name::kDerived, Name::kOther}) {
    for (bool gone : {false, true}) {
      for (bool dead : {false, true}) {
        for (Recording record : {Recording::kMade, Recording::kFailed}) {
          ProveRecord(
              {.name = name, .gone = gone, .dead = dead, .record = record});
        }
      }
    }
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
