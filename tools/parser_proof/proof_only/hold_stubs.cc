// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proof of a last open's end (harness_end_last_open.cc) needs beside
// release_stubs.cc: the statements of the hold's row.
#include <cstdint>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/release_ghost.h"

namespace dcfs {
namespace {

// The row, for an inode that has one in `inodes`: nothing, and no error, for
// another.
absl::Status WriteHold(InodeId id) {
  Check(id == g_release.id, "hold-inode");
  if (Either("write-hold")) {
    g_release.database_failed = true;
    if (g_release.transactions > 0 && Either("ends-the-transaction")) {
      g_release.ended = true;
    }
    return AnyErrno();
  }
  g_release.rows.held = g_release.exists;
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<bool> IsHeld(Context &, InodeId id) {
  Check(id == g_release.id, "is-held-inode");
  if (Either("is-held")) {
    g_release.database_failed = true;
    return AnyErrno();
  }
  return g_release.rows.held;
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name.
// absl::StatusOr<bool> as it lies in memory, with a value beside an error too,
// which the compiler reads before it knows of the error (io_stubs.cc, RawStat).
struct RawMark {
  uintptr_t status = 0;
  bool value = false;
  RawMark() = default;
  RawMark(const RawMark &) = default;
  RawMark(RawMark &&) = default;
  RawMark &operator=(const RawMark &) = default;
  RawMark &operator=(RawMark &&) = default;
  // NOLINTNEXTLINE(modernize-use-equals-default): it must not be trivial.
  ~RawMark() {}
};
RawMark MutationMarkOf(Context &, InodeId id) __asm__(
    "_ZN4dcfs15HasMutationMarkERNS_7ContextEl");
RawMark MutationMarkOf(Context &, InodeId id) {
  Check(id == g_release.id, "mutation-mark-inode");
  RawMark raw;
  // A status's code as it lies in memory (absl/status/status.h).
  raw.status = 1;
  raw.value = g_release.mutation_row;
  if (Either("has-mutation-mark")) {
    raw.status = (static_cast<uintptr_t>(AnyErrno().raw_code()) << 2) + 1;
  }
  return raw;
}
// NOLINTEND(misc-use-internal-linkage)

// The row, and the attributes unknown.
absl::Status HoldInode(Context &, InodeId id) {
  Check(!g_release.written, "a-written-hold-made-an-opens");
  absl::Status written = WriteHold(id);
  if (written.ok()) g_release.rows.known = false;
  return written;
}

absl::Status MarkWrittenHeld(Context &, InodeId id) {
  Check(g_release.transactions > 0, "statement-outside");
  return WriteHold(id);
}

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves the name.
// The seed of a hash table's order, which no result of a table depends on.
uint8_t TableSeed() __asm__(
    "_ZN4absl12lts_2026081718container_internal17NextHashTableSeedEv");
uint8_t TableSeed() { return 0; }
// The rest of a line (log_stubs.cc).
void *absl_nonnull
LogChars(void *absl_nonnull message, const char *absl_nonnull const &) __asm__(
    "_ZN4absl12lts_2026081712log_internal10LogMessagelsIPKcEERS2_RKT_");
void *absl_nonnull LogChars(void *absl_nonnull message,
                            const char *absl_nonnull const &) {
  return message;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
