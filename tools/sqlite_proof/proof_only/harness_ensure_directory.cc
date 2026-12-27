// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the stand-ins of //tools/parser_proof say of EnsureDirectory
// (dcfs/metadata_cache.cc), over the real SQLite. If it says OK there is such a
// row, which is a directory's from then on: one that was keeps what is known of
// its listing, and any other's is not whole. If it says NotFound there is none;
// any other error is of a call that failed. Without OK all is as it was, and
// every other row always is. A run is of every nodeid, or, with A_CALL_FAILS,
// of a file while any one system call fails with EIO, or none.
#include <optional>

#include "absl/status/status.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

// Whose listing is whole; and one that has no row of a directory yet.
constexpr InodeId kWhole = 3;
constexpr InodeId kNew = 4;

// Checks the rows of both and of inode 2, in World() and in another connection,
// which reads the files, if `made` is the inode that has one more.
void CheckDirectories(InodeId made) {
  auto row_of = [made](InodeId id) {
    return id == made ? std::optional(false) : std::nullopt;
  };
  for (Context *ctx : {&World(), &Reader()}) {
    Check(DirectoryRowIs(*ctx, kWhole, true), "a-whole-listing");
    Check(DirectoryRowIs(*ctx, kNew, row_of(kNew)) &&
              DirectoryRowIs(*ctx, kHeld, row_of(kHeld)),
          "the-other-rows");
  }
}

// Not covered: what harness_get_row.cc does not; the epoch of a listing; the
// root's row; a call in an open transaction, as it is made; and with a failed
// call, any other inode, and the one failure that os_ghost.h names
// (mark_kept_locked).
void Prove() {
  absl::Status whole = MarkDirComplete(World(), kWhole, /*complete=*/true);
  Check(whole.ok(), "the-listing-before");
#ifdef A_CALL_FAILS
  InodeId id = kNew;
  g_os.fail_at = CrucibleInt64("the call that fails");
#else
  InodeId id = CrucibleInt64("id");
#endif
  g_os.armed = true;
  absl::Status ensured = EnsureDirectory(World(), id);
  g_os.armed = false;
#ifdef A_CALL_FAILS
  // The read after the listing before moves a read mark.
  CrucibleAssume(g_os.mark_kept_locked ? 0 : 1,
                 "not that a read mark stays locked", 0);
#endif
  if (!ensured.ok()) {
    if (absl::IsNotFound(ensured)) {
      Check(RowOf(id) == nullptr, "not-found-though-there");
    } else {
      Check(g_os.failed, "an-error-with-no-failure");
    }
    CheckDirectories(/*made=*/0);
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
    return;
  }
  Check(RowOf(id) != nullptr, "made-though-not-there");
  CheckDirectories(id);
#ifdef VACUITY_ACCEPT
  Check(false, "vacuity-accept");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
