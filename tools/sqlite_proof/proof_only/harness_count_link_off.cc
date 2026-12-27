// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// What the stand-ins of //tools/parser_proof say of CountLinkOff
// (dcfs/metadata_cache.cc), over the real SQLite. If it says OK, a row of the
// inode has one link less, unless it had none or its links are not known, and
// there need be no row; an error is of a call that failed, and leaves the row
// as it was. All else that GetAttr says of it, and of every other row, is as it
// was. A run is of every nodeid; with A_CALL_FAILS, of the file of
// cache_world.cc while any one system call fails with EIO, or none; with
// NONE_LEFT, of that file once it has no link left.
#include <cstdint>
#include <span>

#include "absl/status/status.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/metadata_cache.h"
#include "tools/sqlite_proof/proof_only/cache_world.h"
#include "tools/sqlite_proof/proof_only/os_ghost.h"

namespace dcfs {
namespace {

#ifdef A_CALL_FAILS
constexpr std::span<const WorldRow> kRows = std::span(kWorldRows).last<2>();
#else
constexpr std::span<const WorldRow> kRows = kWorldRows;
#endif

// `row` with one link less, if they are known.
WorldRow Counted(WorldRow row) {
  if (row.nlink != UINT32_MAX) --row.nlink;
  return row;
}

bool Say(const WorldRow &row) {
  return Says(World(), row, /*marked=*/false) &&
         Says(Reader(), row, /*marked=*/false);
}

// Not covered: what harness_get_row.cc does not; what GetAttr does not read; a
// call in an open transaction, as it is made; and with a failed call, any other
// row than the file's.
void Prove() {
#if defined(A_CALL_FAILS) || defined(NONE_LEFT)
  InodeId id = kRows.back().id;
#else
  InodeId id = CrucibleInt64("id");
#endif
#ifdef A_CALL_FAILS
  g_os.fail_at = CrucibleInt64("the call that fails");
#elif defined(NONE_LEFT)
  // The one that it has. The row is then to stay as Counted() says.
  absl::Status before = CountLinkOff(World(), id);
  Check(before.ok(), "the-link-before");
#endif
  g_os.armed = true;
  absl::Status counted = CountLinkOff(World(), id);
  g_os.armed = false;
  if (!counted.ok()) {
    Check(g_os.failed && !absl::IsNotFound(counted),
          "an-error-with-no-failure");
    for (const WorldRow &row : kRows) Check(Say(row), "changed-after-an-error");
#ifdef VACUITY_REFUSE
    Check(false, "vacuity-refuse");
#endif
    return;
  }
  for (const WorldRow &row : kRows) {
    if (row.id == id) {
      Check(Say(Counted(row)), "its-row");
    } else {
      Check(Say(row), "another-row");
    }
  }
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
