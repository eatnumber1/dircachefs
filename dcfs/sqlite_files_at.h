// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The cache database, its -wal and its -shm, reached by SQLite with *at calls
// on their directory's descriptor held from startup, never by path once the
// daemon is mounted (docs/rules/design/fds-never-paths.md). The unix VFS
// opens the -shm and the directory itself, not through xOpen (os_unix.c:
// unixOpenSharedMemory, openDirectory), so a VFS wrapping xOpen cannot reach
// them; its table of system calls, which xSetSystemCall replaces
// (sqlite.org/c3ref/vfs.html), reaches every one. The table is the
// process's: one SqliteFilesAt at a time.
#ifndef DCFS_SQLITE_FILES_AT_H_
#define DCFS_SQLITE_FILES_AT_H_

#include <memory>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "dcfs/sqlite.h"

namespace dcfs {

class SqliteFilesAt {
 public:
  // Installs the calls for the directory `dir`, whose canonical path (no
  // symbolic link, no "." or "..", as SQLite's unixFullPathname makes the
  // names it keeps) is `dir_path`. FailedPrecondition if one is installed.
  static absl::StatusOr<std::unique_ptr<SqliteFilesAt>> Install(
      FileDescriptor dir, std::string dir_path);

  // OK if SQLite names `db`'s main database in the directory the installed
  // SqliteFilesAt holds (FailedPrecondition if none is), so that
  // its calls on it, its -wal and its -shm are the held directory's.
  // FailedPrecondition, naming SQLite's name, if not: a bind mount, a
  // deleted directory or a name that is not canonical would leave those
  // calls going by path. The daemon checks it once its database is open.
  static absl::Status Reaches(const sqlite3::Connection &db);

  // Renames the cache database `name`, a file of the held directory, then
  // its -wal and its -shm to NAME.poisoned and so on, over an older one
  // (rename(2) replaces it); one not there takes the older file of its name
  // away, so the .poisoned files are one set. The database first: a -wal
  // left beside the fresh database the next start makes is deleted by
  // SQLite, not recovered (pagerOpenWalIfPresent, SQLite 3.53.4). Stops at
  // the first failure. FailedPrecondition if none is installed. Only once
  // the database is closed: SQLite's own calls on the files go by name.
  static absl::Status RenameAside(std::string_view name);

  // Puts SQLite's own calls back. Only once no connection is open: an open
  // database's later calls would go by path again.
  ~SqliteFilesAt();

  SqliteFilesAt(const SqliteFilesAt &) = delete;
  SqliteFilesAt &operator=(const SqliteFilesAt &) = delete;
  SqliteFilesAt(SqliteFilesAt &&) = delete;
  SqliteFilesAt &operator=(SqliteFilesAt &&) = delete;

 private:
  SqliteFilesAt() = default;
};

}  // namespace dcfs

#endif  // DCFS_SQLITE_FILES_AT_H_
