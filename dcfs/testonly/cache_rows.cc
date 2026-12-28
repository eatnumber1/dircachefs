// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/cache_rows.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"

namespace dcfs {
namespace {

// At most this much of a file in one call: 1 GiB, below the kernel's limit.
constexpr size_t kCopyBytes = size_t{1} << 30U;
constexpr mode_t kCopyMode = 0600;

// Copies the file `from` to `to`, which is new.
absl::Status CopyFile(const std::string &from, const std::string &to) {
  ASSIGN_OR_RETURN(FileDescriptor in,
                   BackingOpenat(DirFd::kCwd, from, O_RDONLY | O_CLOEXEC));
  ASSIGN_OR_RETURN(
      FileDescriptor out,
      BackingOpenat(DirFd::kCwd, to, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC,
                    kCopyMode));
  // One call copies less than all when it is interrupted.
  off_t offset = 0;
  while (true) {
    ASSIGN_OR_RETURN(size_t copied, Sendfile(out, in, offset, kCopyBytes));
    if (copied == 0) break;
    offset += static_cast<off_t>(copied);
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<std::vector<InodeId>> ListDirty(Context &ctx) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                   ctx.db.Prepared("SELECT inode FROM dirty ORDER BY inode"));
  std::vector<InodeId> ids;
  RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
    ids.push_back(row.Column<int64_t>(0));
    return absl::OkStatus();
  }));
  return ids;
}

absl::Status ExecOnCache(const std::string &path, std::string_view sql) {
  ASSIGN_OR_RETURN(sqlite3::Connection db,
                   sqlite3::ConnectionFactory{.path = path}.Open());
  RETURN_IF_ERROR(db.Exec(sql));
  return db.Close();
}

absl::StatusOr<int64_t> CountInCache(const std::string &path,
                                     std::string_view sql) {
  // A daemon holds its database with locking_mode=EXCLUSIVE, so ask a copy. In
  // /tmp, since the test's own directory can be on a frozen filesystem.
  ASSIGN_OR_RETURN(std::string directory, MakeTempDirectory("/tmp", "rows_"));
  absl::Cleanup remove = [&directory] { RemoveAll(directory); };
  std::string copy = absl::StrCat(directory, "/copy.db");
  RETURN_IF_ERROR(CopyFile(path, copy));
  // The last close of a database removes its log.
  absl::Status log =
      CopyFile(absl::StrCat(path, "-wal"), absl::StrCat(copy, "-wal"));
  if (!absl::IsNotFound(log)) RETURN_IF_ERROR(log);
  sqlite3::ConnectionFactory factory = {.path = copy, .only_look = true};
  ASSIGN_OR_RETURN(sqlite3::Connection db, factory.Open());
  ASSIGN_OR_RETURN(sqlite3::Statement count,
                   sqlite3::Statement::Prepare(db, sql));
  RETURN_IF_ERROR(count.Step().status());
  return count.Column<int64_t>(0);
}

}  // namespace dcfs
