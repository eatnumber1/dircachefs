// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Fails a step of a statement of dcfs's as a site of the fault sweep
// (FaultSweep, by_path), with a wrapper of sqlite3_step.

#include <string_view>

#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "dcfs/testonly/fs_faults.h"
#include "sqlite3.h"

namespace dcfs {
namespace {

// Whether this step of `stmt` is the call to fail. The checker's statements
// (kCheckerSql in dcfs/testonly/invariant_checker.cc) are not dcfs's, a
// rollback that is not made leaves nothing to check, and the release of a
// savepoint within a transaction does no I/O.
bool FailStep(sqlite3_stmt *stmt) {
  std::string_view sql = absl::NullSafeStringView(sqlite3_sql(stmt));
  if (!Sweep().by_path || absl::StartsWith(sql, "/*invariant-checker*/") ||
      absl::StartsWith(sql, "ROLLBACK") || absl::StartsWith(sql, "RELEASE")) {
    return false;
  }
  return InjectedFault(absl::StrCat(kStepOf, sql)) != 0;
}

}  // namespace
}  // namespace dcfs

extern "C" {

int __real_sqlite3_step(sqlite3_stmt *stmt);
decltype(__real_sqlite3_step) __wrap_sqlite3_step;
int __wrap_sqlite3_step(sqlite3_stmt *stmt) {
  if (!dcfs::FailStep(stmt)) return __real_sqlite3_step(stmt);
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm("__dcfs_wrapper_calls_sqlite3_step"){
          dcfs::WrapperScope::kScenario, ""};
  calls.Fired();
  sqlite3_set_errmsg(sqlite3_db_handle(stmt), SQLITE_IOERR_READ, "injected");
  return SQLITE_IOERR_READ;
}

}  // extern "C"
