// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/sqlite_files_at.h"

#include <fcntl.h>
#include <sqlite3.h>
#include <sys/types.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/fd_raw.h"
#include "bedrock/status.h"
#include "dcfs/sqlite.h"

namespace dcfs {
namespace {

// The unix VFS's calls this replaces, as its table names them, with the type
// of each (os_unix.c, aSyscall).
using OpenCall = int (*)(const char *, int, int);
using AccessCall = int (*)(const char *, int);
using StatCall = int (*)(const char *, struct stat *);
using UnlinkCall = int (*)(const char *);
using OpenDirectoryCall = int (*)(const char *, int *);

// What Install holds while it is installed. Written by Install before any
// replaced call can run and read by them after; cleared by ~SqliteFilesAt,
// which puts SQLite's calls back first.
struct Held {
  FileDescriptor dir;
  std::string dir_path;
  // SQLite's own calls, for every other path, as its table holds them.
  sqlite3_syscall_ptr open = nullptr;
  sqlite3_syscall_ptr access = nullptr;
  sqlite3_syscall_ptr stat = nullptr;
  sqlite3_syscall_ptr lstat = nullptr;
  sqlite3_syscall_ptr unlink = nullptr;
  sqlite3_syscall_ptr open_directory = nullptr;
};
Held *g_held = nullptr;

// sqlite3_syscall_ptr is SQLite's generic function pointer type: its table
// holds each call as one, and os_unix.c casts it back to the call's type.
template <typename Call>
Call Own(sqlite3_syscall_ptr call) {
  return reinterpret_cast<Call>(call);
}

template <typename Call>
sqlite3_syscall_ptr Generic(Call call) {
  return reinterpret_cast<sqlite3_syscall_ptr>(call);
}

// The name of `path` in the held directory, if that is its directory: a
// path SQLite made by appending "/NAME" (or "-wal", "-shm" to such a path)
// to the directory's canonical path.
std::optional<std::string_view> NameInDir(std::string_view rest) {
  if (!absl::ConsumePrefix(&rest, g_held->dir_path)) return std::nullopt;
  if (g_held->dir_path != "/" && !absl::ConsumePrefix(&rest, "/")) {
    return std::nullopt;
  }
  if (rest.empty() || absl::StrContains(rest, '/')) return std::nullopt;
  return rest;
}

// -1 with errno set, as the call SQLite expects fails.
int Fail(const absl::Status &status) {
  errno = StatusToErrno(status);
  return -1;
}

int Open(const char *path, int flags, int mode) {
  std::optional<std::string_view> name = NameInDir(path);
  if (!name.has_value()) return Own<OpenCall>(g_held->open)(path, flags, mode);
  absl::StatusOr<FileDescriptor> fd =
      BackingOpenat(g_held->dir, *name, flags, static_cast<mode_t>(mode));
  if (!fd.ok()) return Fail(fd.status());
  // SQLite owns and closes it (its "close" call).
  return FdAccess::Release(*std::move(fd));
}

int StatAt(const char *path, struct stat *buf, int flags,
           sqlite3_syscall_ptr own) {
  std::optional<std::string_view> name = NameInDir(path);
  if (!name.has_value()) return Own<StatCall>(own)(path, buf);
  absl::StatusOr<struct stat> st = BackingFstatat(g_held->dir, *name, flags);
  if (!st.ok()) return Fail(st.status());
  *buf = *st;
  return 0;
}

int Stat(const char *path, struct stat *buf) {
  return StatAt(path, buf, 0, g_held->stat);
}

int Lstat(const char *path, struct stat *buf) {
  return StatAt(path, buf, AT_SYMLINK_NOFOLLOW, g_held->lstat);
}

// SQLite asks access(2) whether a file exists (F_OK) or can be read and
// written (R_OK|W_OK, unixAccess's SQLITE_ACCESS_READWRITE). The daemon runs
// as root (RequireRoot), whom access(2) lets read and write any file that
// exists on a writable filesystem, and the cache database's directory is one
// (the daemon creates the database in it): a file that exists is the answer
// for both.
int Access(const char *path, int mode) {
  std::optional<std::string_view> name = NameInDir(path);
  if (!name.has_value()) return Own<AccessCall>(g_held->access)(path, mode);
  absl::StatusOr<struct stat> st = BackingFstatat(g_held->dir, *name);
  if (!st.ok()) return Fail(st.status());
  return 0;
}

int Unlink(const char *path) {
  std::optional<std::string_view> name = NameInDir(path);
  if (!name.has_value()) return Own<UnlinkCall>(g_held->unlink)(path);
  absl::Status removed = BackingUnlinkat(g_held->dir, *name, 0);
  if (!removed.ok()) return Fail(removed);
  return 0;
}

// SQLite's openDirectory: the directory of `path` (as os_unix.c cuts it at
// the last '/'), opened to fsync it; SQLITE_OK with its descriptor in
// `*fd`, or SQLITE_CANTOPEN.
int OpenDirectory(const char *path, int *fd) {
  std::string_view whole = path;
  // Up to the last '/', or "/" itself; a name with no '/' is relative, never
  // the held directory's (its path is absolute).
  std::string_view dir = whole.substr(0, std::max<size_t>(whole.rfind('/'), 1));
  if (dir != g_held->dir_path) {
    return Own<OpenDirectoryCall>(g_held->open_directory)(path, fd);
  }
  absl::StatusOr<FileDescriptor> opened =
      BackingOpenat(g_held->dir, ".", O_RDONLY | O_DIRECTORY);
  if (!opened.ok()) {
    *fd = -1;
    errno = StatusToErrno(opened.status());
    return SQLITE_CANTOPEN;
  }
  *fd = FdAccess::Release(*std::move(opened));
  return SQLITE_OK;
}

// One replaced call: its name in the unix VFS's table, the replacement, and
// where SQLite's own goes.
struct Replaced {
  const char *name;
  sqlite3_syscall_ptr call;
  sqlite3_syscall_ptr *own;
};

constexpr const char *kReplacedNames[] = {"open",  "access", "stat",
                                          "lstat", "unlink", "openDirectory"};

// Puts SQLite's own calls back, then lets go of what Install held.
void Uninstall(sqlite3_vfs *unix_vfs) {
  // A null call puts the table's default back (sqlite.org/c3ref/vfs.html).
  for (const char *name : kReplacedNames) {
    (void)unix_vfs->xSetSystemCall(unix_vfs, name, nullptr);
  }
  delete std::exchange(g_held, nullptr);
}

// `status`, or OK if it says that the file was not there.
absl::Status OkIfMissing(absl::Status status) {
  if (StatusToErrno(status) == ENOENT) return absl::OkStatus();
  return status;
}

}  // namespace

absl::StatusOr<std::unique_ptr<SqliteFilesAt>> SqliteFilesAt::Install(
    FileDescriptor dir, std::string dir_path) {
  if (g_held != nullptr) {
    return absl::FailedPreconditionError(
        "SQLite's calls are already made on a held directory");
  }
  sqlite3_vfs *unix_vfs = sqlite3_vfs_find("unix");
  // xGetSystemCall and xSetSystemCall came with version 3 of sqlite3_vfs.
  constexpr int kSystemCallsVersion = 3;
  if (unix_vfs == nullptr || unix_vfs->iVersion < kSystemCallsVersion) {
    return absl::InternalError("SQLite has no unix VFS with xSetSystemCall");
  }
  auto held = std::make_unique<Held>();
  held->dir = std::move(dir);
  held->dir_path = std::move(dir_path);
  Replaced replaced[] = {
      {.name = "open", .call = Generic(&Open), .own = &held->open},
      {.name = "access", .call = Generic(&Access), .own = &held->access},
      {.name = "stat", .call = Generic(&Stat), .own = &held->stat},
      {.name = "lstat", .call = Generic(&Lstat), .own = &held->lstat},
      {.name = "unlink", .call = Generic(&Unlink), .own = &held->unlink},
      {.name = "openDirectory",
       .call = Generic(&OpenDirectory),
       .own = &held->open_directory},
  };
  for (const Replaced &call : replaced) {
    *call.own = unix_vfs->xGetSystemCall(unix_vfs, call.name);
    if (*call.own == nullptr) {
      return absl::InternalError(
          absl::StrCat("SQLite's unix VFS has no call ", call.name));
    }
  }
  // Every one of SQLite's own calls is known before the first is replaced.
  g_held = held.release();
  for (const Replaced &call : replaced) {
    if (unix_vfs->xSetSystemCall(unix_vfs, call.name, call.call) != SQLITE_OK) {
      Uninstall(unix_vfs);
      return absl::InternalError(
          absl::StrCat("SQLite refused to replace its call ", call.name));
    }
  }
  return std::unique_ptr<SqliteFilesAt>(new SqliteFilesAt());
}

absl::Status SqliteFilesAt::Reaches(const sqlite3::Connection &db) {
  if (g_held == nullptr) {
    return absl::FailedPreconditionError(
        "SQLite's calls are not made on a held directory");
  }
  // NULL for no such database (none here: "main" always is), "" for a
  // temporary or in-memory one.
  std::string_view main =
      absl::NullSafeStringView(sqlite3_db_filename(db.Get(), "main"));
  if (NameInDir(main).has_value()) return absl::OkStatus();
  return absl::FailedPreconditionError(
      absl::StrCat("SQLite names the cache database ", main, ", not a file in ",
                   g_held->dir_path, ": its calls on it would go by path"));
}

absl::Status SqliteFilesAt::RenameAside(std::string_view name) {
  if (g_held == nullptr) {
    return absl::FailedPreconditionError(
        "SQLite's calls are not made on a held directory");
  }
  const FileDescriptor &dir = g_held->dir;
  for (std::string_view suffix : {"", "-wal", "-shm"}) {
    std::string file = absl::StrCat(name, suffix);
    std::string aside = absl::StrCat(file, ".poisoned");
    absl::Status renamed = BackingRenameat2(dir, file, dir, aside, 0);
    if (renamed.ok()) continue;
    RETURN_IF_ERROR(OkIfMissing(std::move(renamed)));
    RETURN_IF_ERROR(OkIfMissing(BackingUnlinkat(dir, aside, 0)));
  }
  return absl::OkStatus();
}

SqliteFilesAt::~SqliteFilesAt() { Uninstall(sqlite3_vfs_find("unix")); }

}  // namespace dcfs
