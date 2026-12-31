// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the stand-ins of //tools/parser_proof say of FillXattrs
// (dcfs/metadata_cache.cc), over the real SQLite, for one file, while any one
// system call fails with EIO, or none. True is said once the file's set is
// recorded whole: each xattr that was given has its value, and no other is
// there. With WITHHELD, for a file whose stores dcfs may not see, the
// capability is not known then. If not true, all is as it was: with REFUSED
// false is said, for the file has changed since the set was read, or a dead
// mount may write it; else it is an error, of a call that failed.
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

constexpr WorldRow kFile = kWorldRows.back();

// What is given: the capability, and another. (Of a capability that is withheld
// and another one a run takes 28 GB.)
#ifdef NONE_GIVEN
constexpr bool kGiven = false;
#else
constexpr bool kGiven = true;
#endif
#ifdef WITHHELD
constexpr bool kWithheld = true;
#else
constexpr bool kWithheld = false;
#endif
constexpr bool kOtherGiven = kGiven && !kWithheld;
#ifdef REFUSED
constexpr bool kRefused = true;
#else
constexpr bool kRefused = false;
#endif

// Their values fill no string's own bytes (kWorldRows says why).
constexpr std::string_view kCapability = "a-capability-of-24-bytes";
constexpr std::string_view kOther = "user.another-attribute";
constexpr std::string_view kOthersValue = "the-value-of-another-one";
constexpr std::string_view kNotGiven = "user.of-no-attribute-at";

// What the cache says of an xattr: that there is none, or its value, or if null
// that it is not known.
struct Said {
  bool none = false;
  std::optional<std::string_view> value = std::nullopt;
};
constexpr Said kNone = {.none = true};
constexpr Said kNotKnown = {};

bool Gives(Context &ctx, std::string_view name, const Said &said) {
  absl::StatusOr<std::optional<std::string>> read =
      GetXattr(ctx, kFile.id, name);
  if (!read.ok()) return said.none && absl::IsNotFound(read.status());
  if (said.none || read->has_value() != said.value.has_value()) return false;
  return !read->has_value() || **read == *said.value;
}

// What it says of the capability after the fill.
Said CapabilityAfter() {
  if (kWithheld) return kNotKnown;
  return kGiven ? Said{.value = kCapability} : kNone;
}

// Checks what World() says, and another connection, which reads the files.
void CheckFile(bool filled) {
  Said capability = filled ? CapabilityAfter() : Said{.value = "\x01"};
  Said other = kNotKnown;
  if (filled) other = kOtherGiven ? Said{.value = kOthersValue} : kNone;
  for (Context *ctx : {&World(), &Reader()}) {
    absl::StatusOr<bool> whole = XattrsRecordedWhole(*ctx, kFile.id);
    Check(whole.ok() && *whole == filled, "whether-its-set-is-whole");
    Check(Gives(*ctx, kCapabilityXattr, capability), "its-capability");
    Check(Gives(*ctx, kOther, other), "its-other-one");
    Check(Gives(*ctx, kNotGiven, filled ? kNone : kNotKnown), "one-not-given");
    Check(Says(*ctx, kFile, /*marked=*/false), "its-row");
  }
  // Of the files alone: of World() too a run takes 28 GB.
  absl::StatusOr<bool> others = XattrsRecordedWhole(Reader(), kHeld);
  Check(others.ok() && !*others, "another-files-set");
  Check(HasCapability(Reader(), kHeld, /*has=*/true), "another-files");
}

// Makes the snapshot of the caller too old, or the file one of a dead mount.
void Refuse(Context &ctx) {
  if (CrucibleInt8("why") == 0) {
    AdvanceGuard(ctx, kFile.id);
  } else {
    ctx.dead_held.insert(kFile.id);
  }
}

// Not covered: what harness_get_row.cc does not; a call in an open transaction,
// as a release makes it, with the file in Context::written, for which the
// capability is withheld too; a set of more, of other names or of longer
// values; a file that has a set recorded whole before; another inode, or one
// without a row; a mutation in flight; a capability that is withheld though
// none is given, or with another xattr; and the rules for mountpoint names.
void Prove() {
  Context &ctx = World();
  std::vector<std::pair<std::string, std::string>> xattrs;
  if (kGiven) {
    // Room for both: none is moved.
    xattrs.reserve(2);
    xattrs.emplace_back(kCapabilityXattr, kCapability);
    if (kOtherGiven) xattrs.emplace_back(kOther, kOthersValue);
  }
  RemovedIdentities removed;
  if (kWithheld) {
    removed.NoteReinstated(AnswerMark(ctx.answers, kFile.id), kFile.id);
    ctx.removed = &removed;
  }
  CacheFill snapshot = BeginFill(ctx);
  if (kRefused) Refuse(ctx);
  g_os.fail_at = CrucibleInt64("the call that fails");
  g_os.armed = true;
  absl::StatusOr<bool> filled = FillXattrs(ctx, snapshot, kFile.id, xattrs);
  g_os.armed = false;
  Check(!ctx.db.InTransaction(), "left-open");
  if (!filled.ok()) {
    Check(g_os.failed && !absl::IsNotFound(filled.status()),
          "an-error-with-no-failure");
    CheckFile(/*filled=*/false);
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
    return;
  }
  Check(*filled != kRefused, "whether-it-is-filled");
  CheckFile(*filled);
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
}

}  // namespace

// Room in the tables of the clock that the withheld run marks: the setup makes
// it natively, for crux cannot follow a table's allocation.
void EndOfSetup() {
  if (!kWithheld) return;
  World().answers.inflight.reserve(2);
  World().answers.touched.reserve(2);
}

}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
