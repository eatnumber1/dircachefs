// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A fault for the crash sweep's self-check (CrashSitesTest in
// dcfs/dir_cache_fs_sweep_test.cc): phase 1 no longer marks a row's attributes
// unknown. The statements that do (kSqlInvalidateAttr, kSqlInvalidateRemoved
// and kSqlInvalidateLinked in dcfs/sql_statements.h) are replaced by an update
// of the same row that leaves its mark, so that sqlite3_changes() still says
// whether the row exists (MarkAttrsUnknown reads it: NoInode on 0) and the
// request goes on as it would; recovery's own marks
// (kSqlRecoverInvalidateInodes) are other statements and run. Linked, with
// -Wl,--wrap=sqlite3_step, only into
// //dcfs:dir_cache_fs_crash_sites_attrs_fault_test.

#include <memory>
#include <string>
#include <string_view>

#include "absl/strings/str_replace.h"
#include "absl/strings/string_view.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "sqlite3.h"

extern "C" {

int __real_sqlite3_step(sqlite3_stmt *stmt);
// The prototype of the function the linker's --wrap calls instead.
decltype(__real_sqlite3_step) __wrap_sqlite3_step;

int __wrap_sqlite3_step(sqlite3_stmt *stmt) {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm(
          "__dcfs_wrapper_calls_"
          "sqlite3_step"){dcfs::WrapperScope::kScenario, ""};
  calls.Fired();
  std::string_view sql = absl::NullSafeStringView(sqlite3_sql(stmt));
  if (!sql.starts_with("UPDATE inodes SET attrs_valid = 0") ||
      !sql.ends_with("WHERE id = ?")) {
    return __real_sqlite3_step(stmt);
  }
  // The same statement with the row's id bound, made a no-op.
  std::unique_ptr<char, void (*)(void *)> expanded(sqlite3_expanded_sql(stmt),
                                                   sqlite3_free);
  if (expanded == nullptr) return SQLITE_NOMEM;
  std::string noop =
      absl::StrReplaceAll(absl::NullSafeStringView(expanded.get()),
                          {{"attrs_valid = 0", "attrs_valid = attrs_valid"}});
  // sqlite3_exec steps through this wrapper too: noop is another statement.
  int rc = sqlite3_exec(sqlite3_db_handle(stmt), noop.c_str(), nullptr, nullptr,
                        nullptr);
  return rc == SQLITE_OK ? SQLITE_DONE : rc;
}

}  // extern "C"
