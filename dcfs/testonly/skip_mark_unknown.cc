// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A fault for trace validation's test-first check (formal/README.md, "Trace
// validation"): phase 1 no longer marks names unknown. Every statement that
// would store a dentry as 'unknown' (MarkUnknown, via PutDentry) is
// skipped as if it had run. Linked, with -Wl,--wrap=sqlite3_step, only into
// //dcfs:dir_cache_fs_fault_skip_mark_unknown_test, whose trace validation
// (//dcfs:trace_fault_skip_mark_unknown_test) must reject the trace at that
// phase 1.

#include <string_view>

#include "absl/strings/match.h"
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
  char *expanded = sqlite3_expanded_sql(stmt);
  std::string_view sql = absl::NullSafeStringView(expanded);
  const bool skip = sql.starts_with("INSERT INTO dentries") &&
                    absl::StrContains(sql, "'unknown'");
  sqlite3_free(expanded);
  if (skip) return SQLITE_DONE;
  return __real_sqlite3_step(stmt);
}

}  // extern "C"
