// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the stubs of dcfs's calls (io_stubs.cc) keep for the harnesses of the
// functions that make them: the thread, the request and the file, as the calls
// have left them.
#ifndef TOOLS_PARSER_PROOF_IO_GHOST_H_
#define TOOLS_PARSER_PROOF_IO_GHOST_H_

#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <span>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "bedrock/credentials.h"
#include "tools/kernel_proof/credential_calls.h"

namespace dcfs {

struct IoGhost {
  // The thread, as the stand-ins of the kernel's calls keep it.
  CredentialThread thread = {};
  // Whether the kernel refused a call that it could have done, and whether it
  // refused the last one of those that change the thread.
  bool refused = false;
  bool last_refused = false;
  // The errno of the first call that it refused.
  int first_refusal = 0;

  // The request: who asks, what is to be written, and where; and, where it is
  // written past the page cache, the copy that is aligned for that.
  const Credentials *absl_nullable caller = nullptr;
  std::span<const char> aligned;
  std::span<const char> data;
  off_t offset = 0;
  // The file: its size, how many of the bytes it has taken, and in how many
  // writes. After `most_writes` a run is not looked at further, or, if
  // `no_more`, a further one is wrong.
  off_t file_size = 0;
  size_t taken = 0;
  int writes = 0;
  int most_writes = 0;
  bool no_more = false;
  // Whether a write was asked for, and whether the calls are the body's of the
  // switch (run_as_caller_stub.cc).
  bool asked = false;
  bool as_caller = false;
  // The errno that the request ends with, if it stopped here: 0 for none. And
  // whether an append is owed first: the file took no write at an offset, which
  // was its end.
  int error = 0;
  bool append_owed = false;
  // Whether that is the sync's, of bytes that the file has taken.
  bool sync_failed = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern IoGhost g_io __asm__("proof_io_ghost");

void Check(bool condition, const void *absl_nonnull what);
void Assume(bool condition);
// Any answer, and any errno the kernel has.
bool Either(const void *absl_nonnull name);
uint32_t Any32(const void *absl_nonnull name);
uint32_t Any32UpTo(const void *absl_nonnull name, uint32_t most);
uint64_t Any64(const void *absl_nonnull name);
absl::Status AnyErrno();
// What a statement of the database may fail with (bedrock/sqlite.cc:
// MakeSqliteStatus): a code with no errno, or the EIO or the ENOMEM that dcfs
// gives it. Never NotFound, which would say that there is no row. Of SQLite's
// codes only SQLITE_NOTFOUND becomes that (Sqlite3ErrorCodeToCanonical), and no
// statement returns it: SQLite gives it to sqlite3_file_control, xSetSystemCall
// and sqlite3_vtab_rhs_value alone (sqlite.org/rescode.html#notfound). (An EIO
// has UNKNOWN here for its code, as errno_stubs.cc gives it, not SQLite's.)
absl::Status AnyDatabaseError();

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_IO_GHOST_H_
