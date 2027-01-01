// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/fsck.h"

#include <fcntl.h>
#include <linux/limits.h>
// WIFEXITED and WEXITSTATUS: misc-include-cleaner
// attributes the POSIX macros to this C header (docs/style.md, "A POSIX
// macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>
#include <sys/types.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/container/fixed_array.h"
#include "absl/functional/function_ref.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "dcfs/cache_failure.h"
#include "dcfs/cache_mark.h"
#include "dcfs/disk_wait.h"
#include "dcfs/fsck_source.h"
#include "dcfs/held_mounts.h"
#include "dcfs/instance_lock.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_dcfs.h"
#include "dcfs/sql_statements.h"
#include "dcfs/version.h"
#include "sqlite3.h"

namespace dcfs {
namespace {

// findmnt(8) (util-linux) is run by this path; /bin is a symlink to /usr/bin
// on merged-usr systems.
constexpr char kFindmntProgram[] = "/bin/findmnt";
constexpr char kUsage[] =
    "usage: fsck.dcfs [-apynf] [--with-source] [-C[FD]] [-o OPTIONS] DEVICE";

// chosen: how many findings of one kind a line names. The rest are as corrupt.
constexpr size_t kMostNamed = 3;

// chosen: how much of a file ReadWhole reads at once.
constexpr size_t kReadSize = size_t{1} << 16;

// Runs `path` as `argv0 words...`, its standard output collected in `captured`
// when it is given (standard input and error are ours). The exit status, as
// fsck(8) would see it from a checker: the program's own; kFsckOperational if
// it died of a signal (the one caller only asks whether the status is zero).
absl::StatusOr<int> RunChecker(const std::string &path,
                               const std::string &argv0,
                               const std::vector<std::string> &words,
                               std::string *captured) {
  std::vector<std::string> argv = {argv0};
  argv.insert(argv.end(), words.begin(), words.end());
  ASSIGN_OR_RETURN(
      ProgramRun run,
      RunProgram(path, argv,
                 captured != nullptr ? Capture::kStdout : Capture::kNothing));
  if (captured != nullptr) *captured = std::move(run.output);
  if (WIFEXITED(run.wait_status)) return WEXITSTATUS(run.wait_status);
  return kFsckOperational;
}

// The options of the fstab line whose source is `device`, as findmnt prints
// them (comma-separated).
absl::StatusOr<std::string> FstabOptions(const std::string &device) {
  std::string out;
  absl::StatusOr<int> ran =
      RunChecker(kFindmntProgram, "findmnt",
                 {"--fstab", "--noheadings", "--raw", "--output", "OPTIONS",
                  "--source", device},
                 &out);
  if (!ran.ok()) return ran.status();
  const std::string first(absl::StripAsciiWhitespace(
      std::string_view(out).substr(0, out.find('\n'))));
  if (*ran != 0 || first.empty()) {
    return NotFoundErrorBuilder()
           << "no line in /etc/fstab (as findmnt reads it) has the source "
           << EscapeBytes(device)
           << "; name the dcfs options with -o to check a filesystem by hand";
  }
  return first;
}

// What looking at an open cache database found.
struct Finding {
  enum class Kind { kOk, kCorrupt, kNewer, kLocked, kUnread, kKeep };
  Kind kind = Kind::kOk;
  std::string detail;                   // for every kind but kOk
  std::vector<std::string> notes = {};  // for kOk: things worth saying
};

// The first few rows of a query's first column.
absl::StatusOr<std::vector<std::string>> FirstRows(sqlite3::Connection &db,
                                                   std::string_view sql,
                                                   size_t most) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(sql));
  std::vector<std::string> rows;
  RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
    if (rows.size() < most) rows.push_back(row.Column<std::string>(0));
    return absl::OkStatus();
  }));
  return rows;
}

// Where a lower layer's Status is itself the domain answer (fsck's findings),
// its message is the text of the finding.
std::string_view StatusToString(const absl::Status &status) {
  return status.message();
}

Finding Corrupt(std::string detail) {
  return Finding{.kind = Finding::Kind::kCorrupt, .detail = std::move(detail)};
}

// A look at the database that failed with `status` (`what`, a clause), which
// says nothing of what it holds.
Finding Unread(std::string_view what, const absl::Status &status) {
  if (sqlite3::SaysLocked(status)) {
    return Finding{
        .kind = Finding::Kind::kLocked,
        .detail = absl::StrCat("is locked: ", StatusToString(status))};
  }
  return Finding{.kind = Finding::Kind::kUnread,
                 .detail = absl::StrCat("could not be checked (", what,
                                        "): ", StatusToString(status))};
}

// A look at the open database that failed with `status`: damage only if that
// says so.
Finding Failed(std::string_view what, const absl::Status &status) {
  if (!SaysDamage(status)) return Unread(what, status);
  return Corrupt(absl::StrCat(what, ": ", StatusToString(status)));
}

// Whether an open that failed with `status` says that the database is damaged.
// Only SQLite's word counts: dcfs's own refuses a cache that is whole, where
// its filesystem has no shared memory.
bool OpenSaysDamage(const absl::Status &status) {
  return sqlite3::GetSqliteCodeFromStatus(status).ok() && SaysDamage(status);
}

// OK if all of `file` can be read.
absl::Status ReadWhole(const FileDescriptor &file) {
  absl::FixedArray<char> buffer(kReadSize);
  off_t at = 0;
  for (size_t read = buffer.size(); read != 0;) {
    ASSIGN_OR_RETURN(read,
                     BackingPread(file, buffer.data(), buffer.size(), at));
    at += static_cast<off_t>(read);
  }
  return absl::OkStatus();
}

// The database, held for a look alone (CheckCacheDatabase has its instance
// lock).
absl::StatusOr<sqlite3::Connection> OpenToLook(const std::string &path) {
  // SQLite would play it back into the database at the first read, whatever
  // the connection may write. Only a crash while a database was made leaves
  // one: in WAL mode there is none.
  absl::Status journal =
      BackingFstatat(DirFd::kCwd, absl::StrCat(path, "-journal"),
                     AT_SYMLINK_NOFOLLOW)
          .status();
  if (journal.ok()) {
    return FailedPreconditionErrorBuilder()
           << "a rollback journal (-journal) is beside it";
  }
  if (StatusToErrno(journal) != ENOENT) return journal;
  sqlite3::ConnectionFactory look = {
      .path = path, .flags = SQLITE_OPEN_READWRITE, .only_look = true};
  ASSIGN_OR_RETURN(sqlite3::Connection db, look.Open());
  // Inspect names a row that breaks one, with its column and value.
  RETURN_IF_ERROR(db.Exec("PRAGMA ignore_check_constraints=ON"));
  return db;
}

// A root can be read again from SOURCE. The connections of earlier mounts
// and the notes of hidden names cannot (schema.sql, kTablesOfNotes). Even
// one bad connection number may hide a mount still serving writes. A check
// against the source deletes no root, damaged or not.
Finding StoredValueFailure(sqlite3::Connection &db, const absl::Status &error,
                           bool with_source) {
  Finding found = Failed("stored values unreadable", error);
  if (found.kind != Finding::Kind::kCorrupt) return found;
  if (with_source) {
    return Finding{.kind = Finding::Kind::kKeep,
                   .detail = absl::StrCat("is damaged and not deleted; the "
                                          "cache was not compared with the "
                                          "source: ",
                                          found.detail)};
  }
  // SQLite itself reported damage. There may be no tables to read at
  // all. As for integrity_check, WhyNotDeleted checks for live mounts.
  if (sqlite3::GetSqliteCodeFromStatus(error).ok()) return found;
  absl::StatusOr<bool> records = HasMountsOrNotes(db);
  if (!records.ok()) {
    return Unread("checking for records of earlier mounts and hidden names",
                  records.status());
  }
  if (!*records) return found;
  return Finding{.kind = Finding::Kind::kKeep,
                 .detail = absl::StrCat("is not deleted: it holds records of "
                                        "earlier mounts or hidden names; ",
                                        found.detail)};
}

// The flags and dirty set of a database of the current schema.
Finding Inspect(sqlite3::Connection &db) {
  // The flags that are neither 0 nor 1, and the reasons (dirty.reason) of no
  // kind. PRAGMA integrity_check does not find them: most of the columns have
  // no CHECK, and OpenToLook has it pass over those of the ones that do
  // (dirty, held_inodes, xattrs).
  absl::StatusOr<std::vector<std::string>> flags =
      FirstRows(db, kSqlFsckDamagedFlags, kMostNamed);
  if (flags.ok() && !flags->empty()) {
    return Corrupt(absl::StrCat("holds a flag dcfs never writes: ",
                                absl::StrJoin(*flags, ", ")));
  }

  // Only counted: a row may outlive its inode (schema.sql, dirty).
  int64_t dirty = 0;
  absl::Status read = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(kSqlCountDirty));
    return stmt->ForEachRow([&](sqlite3::Statement &row) {
      dirty = row.Column<int64_t>(0);
      return absl::OkStatus();
    });
  }();
  if (!read.ok()) {
    return Failed("dirty set unreadable", read);
  }
  absl::StatusOr<bool> clean = GetCleanShutdown(db);
  if (!clean.ok()) {
    return Failed("the clean-shutdown flag is unreadable", clean.status());
  }
  if (absl::Status source = GetSourceIdentity(db).status(); !source.ok()) {
    return Failed("the source's identity is unreadable", source);
  }
  // A clean stop leaves no writer's row (FinishRun; formal/dcfs.tla,
  // CleanMeansNoWriterRow): a held_inodes row with a mutation's row.
  std::vector<int64_t> writers;
  absl::Status held = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                     db.Prepared(kSqlHeldMutationRows));
    return stmt->ForEachRow([&](sqlite3::Statement &row) {
      writers.push_back(row.Column<int64_t>(0));
      return absl::OkStatus();
    });
  }();
  if (!held.ok()) {
    return Failed("held files unreadable", held);
  }
  if (*clean && !writers.empty()) {
    return Corrupt(absl::StrCat(
        "marks a clean shutdown with ", writers.size(),
        " files held open for writing (a clean stop leaves none)"));
  }
  // Last, so that a table or column lost that a check above reads is named by
  // that check.
  if (!flags.ok()) {
    return Failed("flags unreadable", flags.status());
  }
  Finding found;
  // The stop makes no sync (russ, 2026-12-22), so a clean stop may leave
  // dirty rows: the next start on this boot over the same mount of the
  // backing carries them, any other start recovers them (StartRun).
  if (*clean && dirty != 0) {
    found.notes.push_back(absl::StrCat(
        "the last run stopped cleanly with ", dirty,
        " dirty entries, which the next mount carries or recovers by "
        "itself"));
  }
  if (!*clean && dirty != 0) {
    found.notes.push_back(absl::StrCat(
        "the last run did not end cleanly: ", dirty,
        " dirty entries, which the next mount recovers by itself"));
  }
  return found;
}

// Opens the database for a look (a check changes nothing: a repair deletes the
// whole thing) and looks: SQLite's integrity_check, the schema version, the
// flags, the dirty set.
Finding InspectDatabase(const std::string &path, bool with_source) {
  absl::StatusOr<sqlite3::Connection> opened = OpenToLook(path);
  if (!opened.ok()) {
    if (!OpenSaysDamage(opened.status())) {
      return Unread("cannot be opened", opened.status());
    }
    return Corrupt(
        absl::StrCat("cannot be opened: ", StatusToString(opened.status())));
  }
  sqlite3::Connection &db = *opened;

  absl::StatusOr<std::vector<std::string>> integrity =
      FirstRows(db, "PRAGMA integrity_check", kMostNamed);
  if (!integrity.ok()) {
    return Failed("integrity_check failed", integrity.status());
  }
  if (integrity->size() != 1 || integrity->front() != "ok") {
    return Corrupt(absl::StrCat("integrity_check found: ",
                                absl::StrJoin(*integrity, "; ")));
  }

  absl::StatusOr<int64_t> version = GetSchemaVersion(db);
  if (!version.ok()) {
    return Failed("has no readable schema version", version.status());
  }
  if (*version > kSchemaVersion) {
    return Finding{.kind = Finding::Kind::kNewer,
                   .detail = absl::StrCat(
                       "has schema version ", *version, ", newer than the ",
                       kSchemaVersion,
                       " this dcfs knows: it was written by a newer "
                       "dcfs and is not corrupt; use that dcfs; otherwise ")};
  }
  if (*version < 1) {
    return Corrupt(absl::StrCat("holds schema version ", *version,
                                ", which dcfs never writes"));
  }
  if (*version < kSchemaVersion) {
    // Nothing below is looked at: its schema need not have the tables and
    // columns.
    return Finding{
        .kind = Finding::Kind::kOk,
        .detail = "",
        .notes = {absl::StrCat(
            "the cache database has schema version ", *version,
            ", older than this dcfs's ", kSchemaVersion, ": the next mount ",
            WhatAStartDoes(*version, kSchemaVersion, kSchemaSteps))}};
  }

  Finding found = Inspect(db);
  if (found.kind != Finding::Kind::kOk) return found;
  absl::Status stored = CheckStoredRootAndValues(db);
  if (!stored.ok()) return StoredValueFailure(db, stored, with_source);
  return found;
}

// If SQLite ran out of memory meanwhile, what it calls damage may
// be only that (OutOfMemoryWatch).
Finding InspectWithMemory(const std::string &path, bool with_source) {
  sqlite3::OutOfMemoryWatch watch;
  Finding found = InspectDatabase(path, with_source);
  if (found.kind != Finding::Kind::kCorrupt || !watch.ran_out()) return found;
  return Finding{.kind = Finding::Kind::kUnread,
                 .detail = "could not be checked: too little memory"};
}

// Whether the database at `path` is damaged, by a second look if the first
// says so. SQLite calls a read that the disk refused malformed too
// (SaysCorrupt), or has it among integrity_check's findings, in words of its
// own. So its file `cache` and its write-ahead log `wal` (ENOENT: there is
// none) are read whole first: an error there is why it could not be checked;
// with none, one that has passed is gone from the second look, whose pages the
// kernel has in memory now.
Finding Judge(const std::string &path, const FileDescriptor &cache,
              const absl::StatusOr<FileDescriptor> &wal, bool with_source) {
  Finding found = InspectWithMemory(path, with_source);
  if (found.kind != Finding::Kind::kCorrupt) return found;
  absl::Status read = ReadWhole(cache);
  if (wal.ok()) {
    read.Update(ReadWhole(*wal));
  } else if (StatusToErrno(wal.status()) != ENOENT) {
    read.Update(wal.status());
  }
  if (read.ok()) return InspectWithMemory(path, with_source);
  return Finding{.kind = Finding::Kind::kUnread,
                 .detail = absl::StrCat(
                     "could not be checked, as it cannot be read: ", read)};
}

// Why the corrupt database at `path` must not be deleted, a clause; empty if
// it may be. Its earlier mounts are judged where held_mounts can still be
// read: one that is damaged says nothing, and at a boot, when fsck(8) runs,
// no mount is left. One that another reason keeps from being read may name one.
std::string WhyNotDeleted(const std::string &path) {
  constexpr std::string_view kNotKnown =
      "whether an earlier dcfs mount of it still lives is not known: ";
  absl::StatusOr<sqlite3::Connection> db = OpenToLook(path);
  if (!db.ok()) {
    if (!OpenSaysDamage(db.status())) {
      return absl::StrCat(kNotKnown, db.status());
    }
    LOG(INFO) << "a corrupt cache's earlier mounts are not known: "
              << db.status();
    return "";
  }
  absl::StatusOr<std::vector<uint32_t>> held = HeldMountsOfThisBoot(*db);
  if (!held.ok()) {
    if (!SaysDamage(held.status())) {
      return absl::StrCat(kNotKnown, held.status());
    }
    LOG(INFO) << "a corrupt cache's earlier mounts are not known: "
              << held.status();
    return "";
  }
  if (held->empty()) return "";
  // Only now: a boot's fsck may run before the kernel has fusectl.
  absl::StatusOr<FileDescriptor> fusectl = MountFusectl();
  if (!fusectl.ok()) {
    return absl::StrCat(kNotKnown, fusectl.status());
  }
  std::vector<DeadConnection> live = LookAtHeldMounts(*held, *fusectl).live;
  return live.empty() ? "" : LiveMountsClause(live);
}

// Whether `arg` is the repair that a boot asks for.
bool IsAutomaticRepairFlag(std::string_view arg) {
  return arg == "-a" || arg == "-p";
}
bool IsRepairFlag(std::string_view arg) {
  return IsAutomaticRepairFlag(arg) || arg == "-y";
}

// It reads the whole source, which nobody may wait for at a boot.
absl::Status RefuseAutomaticRepairFromSource(const FsckArgs &args) {
  if (!args.with_source || args.mode == FsckMode::kReport ||
      absl::c_none_of(args.backing_flags, IsAutomaticRepairFlag)) {
    return absl::OkStatus();
  }
  return InvalidArgumentErrorBuilder()
         << "--with-source repairs with -y, not with -a or -p";
}

// "1 row", "2 rows".
std::string Count(int64_t count, std::string_view one) {
  return absl::StrCat(count, " ", one, count == 1 ? "" : "s");
}

// What cures the differences that are left.
std::string CuresOf(const SourceComparison &found,
                    const SourceToCompare &what) {
  std::string cures =
      "dcfs serves what the cache has. Either something changed the source "
      "while dcfs was not mounted over it, or dcfs has a bug. ";
  int64_t left = found.differences - found.repaired;
  if (!what.repair && found.repairable != 0) {
    bool all = found.repairable == left;
    absl::StrAppend(
        &cures, "The same check with -y in place of -n repairs ",
        all ? "the cache" : absl::StrCat(found.repairable, " of the ", left));
    if (all) return cures;
    absl::StrAppend(&cures, ". ");
  }
  if (found.too_many_to_repair) {
    absl::StrAppend(&cures,
                    "-y repairs nothing here, as too much differs: "
                    "to read a new cache costs no more. ");
  }
  absl::StrAppend(
      &cures, "To serve the source as it is, ",
      DeleteDatabaseAdvice(EscapeBytes(what.cache_db)),
      ". That loses no file; every directory is then read from the disk again "
      "at its next use, and the handles that NFS clients hold become stale");
  return cures;
}

// Says what became of the rows whose object has no name, and why.
void SayNamelessRows(const SourceComparison &found, const SourceToCompare &what,
                     FILE *absl_nonnull out) {
  if (found.deleted_rows != 0) {
    absl::FPrintF(out, "fsck.dcfs: deleted %s, whose object is gone\n",
                  Count(found.deleted_rows, "row"));
  }
  int64_t stay = found.nameless_rows - found.deleted_rows;
  if (stay == 0) return;
  std::string why = found.rows_stay;
  if (why.empty()) {
    why = "their objects may still be there";
    if (found.gone_rows != found.deleted_rows) {
      why = absl::StrCat(found.gone_rows, " of them can go, their objects ",
                         "being gone", what.repair ? "" : ": -y deletes them");
    }
  }
  absl::FPrintF(out, "fsck.dcfs: kept %s whose object has no name: %s\n",
                Count(stay, "row"), why);
}

// Collapses consecutive '/' in `path` so redundant slashes do not look like a
// symlink when comparing with the kernel's canonical path.
std::string CollapseSlashes(std::string_view path) {
  std::string out;
  out.reserve(path.size());
  for (char c : path) {
    if (c == '/' && !out.empty() && out.back() == '/') continue;
    out.push_back(c);
  }
  return out;
}

// How messages name the cache database: the path the user gave, with the real
// one added when they differ (e.g. a symlink or a relative path), and the path
// that deletion advice names (the real one when they differ).
struct DisplayPaths {
  std::string shown;
  std::string advice;
};

DisplayPaths PathsForMessages(std::string_view given, std::string_view target) {
  std::string escaped_given = EscapeBytes(given);
  if (target == CollapseSlashes(given)) {
    return {.shown = escaped_given, .advice = escaped_given};
  }
  std::string escaped_target = EscapeBytes(target);
  return {.shown = absl::StrCat(escaped_given, " (-> ", escaped_target, ")"),
          .advice = std::move(escaped_target)};
}

// Linux include/linux/namei.h MAXSYMLINKS (40); one more iteration reads the
// final missing target after 40 links. Read, not pinned: caps a concurrent
// symlink loop after ENOENT; if the kernel allows more hops, a chain longer
// than 40 fails with ELOOP.
constexpr int kMaxSymlinkSteps = 41;

struct ParentAndName {
  std::string_view parent;
  std::string_view name;
};

// Splits `path` at its last '/': "/a/b" -> ("/a", "b"), "/b" -> ("/", "b"),
// "b" -> (".", "b").
ParentAndName SplitParentAndName(std::string_view path) {
  size_t slash = path.rfind('/');
  if (slash == std::string_view::npos) return {.parent = ".", .name = path};
  return {.parent = slash == 0 ? "/" : path.substr(0, slash),
          .name = path.substr(slash + 1)};
}

// Joins a directory path `dir` and a relative path `name`.
std::string JoinDirAndName(std::string_view dir, std::string_view name) {
  if (dir == "/") return absl::StrCat("/", name);
  return absl::StrCat(dir, "/", name);
}

absl::StatusOr<std::string> ReadLinkAt(const FileDescriptor &dir,
                                       std::string_view name) {
  absl::FixedArray<char> buffer(PATH_MAX);
  ASSIGN_OR_RETURN(size_t length,
                   BackingReadlinkat(dir, name, buffer.data(), buffer.size()));
  return std::string(buffer.data(), length);
}

CacheReport OperationalError(std::string line) {
  return {.status = kFsckOperational, .lines = {std::move(line)}};
}

CacheReport CannotOpen(std::string_view shown, const absl::Status &err) {
  return OperationalError(
      absl::StrCat("cannot open the cache database ", shown, ": ", err));
}

struct MissingLink {
  bool followed = false;         // true if at least one symlink was followed
  FileDescriptor dir;            // target's directory, or link's dir if missing
  std::string name = {};         // final basename when `error` is OK
  std::string missing_dir = {};  // parent that could not be opened
  absl::Status error = absl::OkStatus();
};

// Follows a dangling symlink chain starting at `name` in `dir`, using directory
// descriptors alone (no realpath(3)).
MissingLink WalkMissingLink(FileDescriptor dir, std::string name) {
  bool followed = false;
  for (int step = 0; step < kMaxSymlinkSteps; ++step) {
    absl::StatusOr<std::string> target = ReadLinkAt(dir, name);
    if (!target.ok()) {
      return {.followed = followed,
              .dir = std::move(dir),
              .name = std::move(name),
              .error = StatusToErrno(target.status()) == ENOENT
                           ? absl::OkStatus()
                           : target.status()};
    }
    followed = true;
    ParentAndName next = SplitParentAndName(*target);
    if (next.parent != ".") {
      absl::StatusOr<FileDescriptor> next_dir =
          BackingOpenat(dir, next.parent, O_PATH | O_DIRECTORY);
      if (!next_dir.ok()) {
        return {.followed = true,
                .dir = std::move(dir),
                .missing_dir = std::string(next.parent),
                .error = next_dir.status()};
      }
      dir = *std::move(next_dir);
    }
    name = std::string(next.name);
  }
  return {.followed = true,
          .dir = std::move(dir),
          .error = ErrnoToStatus(ELOOP, "too many levels of symbolic links")};
}

// Handles ENOENT from opening `given`: a plain missing path or a dangling
// symlink whose target directory exists is status 0; a dangling symlink whose
// target directory is missing is status 8 (the daemon creates only the parent
// of cache_db as written, so the next mount fails with ENOENT).
CacheReport CheckMissingCache(
    std::string_view given, std::string_view shown, std::string_view name,
    absl::StatusOr<FileDescriptor> parent_dir,
    absl::FunctionRef<absl::StatusOr<std::string>(const FileDescriptor &)>
        canonical_of) {
  CacheReport report;
  if (!parent_dir.ok()) {
    const absl::Status &err = parent_dir.status();
    if (StatusToErrno(err) != ENOENT) return CannotOpen(shown, err);
    report.lines.push_back(absl::StrCat("no cache database at ", shown,
                                        ": the next mount starts cold"));
    return report;
  }
  MissingLink missing =
      WalkMissingLink(*std::move(parent_dir), std::string(name));
  if (!missing.followed && missing.error.ok()) {
    report.lines.push_back(absl::StrCat("no cache database at ", shown,
                                        ": the next mount starts cold"));
    return report;
  }
  absl::StatusOr<std::string> dir_path = canonical_of(missing.dir);
  if (!dir_path.ok()) {
    return OperationalError(absl::StrCat("cannot name the cache database ",
                                         shown, ": ", dir_path.status()));
  }
  if (!missing.error.ok()) {
    if (missing.missing_dir.empty()) return CannotOpen(shown, missing.error);
    std::string missing_dir =
        missing.missing_dir.starts_with('/')
            ? missing.missing_dir
            : JoinDirAndName(*dir_path, missing.missing_dir);
    return OperationalError(absl::StrCat(
        "cannot open the cache database ", shown, ": the target directory ",
        EscapeBytes(missing_dir), " is missing (", missing.error, ")"));
  }
  DisplayPaths paths =
      PathsForMessages(given, JoinDirAndName(*dir_path, missing.name));
  report.lines.push_back(absl::StrCat("no cache database at ", paths.shown,
                                      ": the next mount starts cold"));
  return report;
}

// Deletes the cache database at `path`, whose lock `locked` holds, only if
// `path` (without following a link) still names the locked inode.
absl::Status DeleteDatabase(const std::string &path,
                            const FileDescriptor &locked) {
  ASSIGN_OR_RETURN(struct stat held, BackingFstat(locked));
  absl::StatusOr<struct stat> named =
      BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW);
  if (!named.ok()) {
    return absl::StatusBuilder(std::move(named).status())
           << EscapeBytes(path) << " no longer names the locked database";
  }
  if (std::pair(named->st_dev, named->st_ino) !=
      std::pair(held.st_dev, held.st_ino)) {
    return FailedPreconditionErrorBuilder()
           << EscapeBytes(path) << " no longer names the locked database";
  }
  for (std::string_view suffix : std::to_array<std::string_view>(
           {"", "-wal", "-shm", CacheMark::kSuffix})) {
    absl::Status removed =
        BackingUnlinkat(DirFd::kCwd, absl::StrCat(path, suffix), 0);
    if (!removed.ok() && StatusToErrno(removed) != ENOENT) {
      return absl::StatusBuilder(std::move(removed))
             << EscapeBytes(path) << suffix;
    }
  }
  return absl::OkStatus();
}

// The cache at `path` was left by a disk that failed, as `failure` says. No
// mount of it lives (CompareWithSource). The exit status.
int DeleteAfterStorageFailure(const std::string &path, std::string_view shown,
                              const FileDescriptor &locked,
                              const absl::Status &failure) {
  LOG(ERROR) << "the disk of the cache database " << shown
             << " failed: " << failure;
  if (absl::Status deleted = DeleteDatabase(path, locked); !deleted.ok()) {
    LOG(ERROR) << "a power loss may leave the cache database damaged, and it "
                  "cannot be deleted: "
               << deleted << "; delete it before the next mount";
    return kFsckOperational | kFsckUncorrected;
  }
  absl::FPrintF(stderr,
                "fsck.dcfs: deleted the cache database %s, which a power loss "
                "might have left damaged: the next mount starts cold. Check "
                "its disk\n",
                shown);
  return kFsckOperational | kFsckCorrected;
}

// Compares the cache with its source and says what it found. The exit status.
int ReportAgainstSource(const SourceToCompare &what, std::string_view shown,
                        const FileDescriptor &locked)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  absl::StatusOr<SourceComparison> found =
      CompareWithSource(what, [](std::string_view line) {
        absl::FPrintF(stderr, "fsck.dcfs: %s\n", line);
      });
  if (!found.ok()) {
    LOG(ERROR) << "the cache was not compared with the source: "
               << found.status();
    return kFsckOperational;
  }
  bool same = found->differences == 0 && found->unread == 0;
  absl::FPrintF(same ? stdout : stderr,
                "fsck.dcfs: compared %s with the source: %s, %d that could not "
                "be read, %s that the next mount reads again, %s whose object "
                "has no name\n",
                Count(found->objects, "object"),
                Count(found->differences, "difference"), found->unread,
                Count(found->left_to_the_start, "row"),
                Count(found->nameless_rows, "row"));
  if (!found->cache_storage.ok()) {
    return DeleteAfterStorageFailure(what.cache_db, shown, locked,
                                     found->cache_storage);
  }
  int status = kFsckOk;
  if (found->unread != 0) status |= kFsckOperational;
  if (found->repaired != 0) {
    status |= kFsckCorrected;
    absl::FPrintF(stderr,
                  "fsck.dcfs: repaired %s: the cache has forgotten what was "
                  "wrong, and the next mount reads it from the source\n",
                  Count(found->repaired, "difference"));
  }
  SayNamelessRows(*found, what, same ? stdout : stderr);
  if (!found->deletion.ok()) {
    status |= kFsckOperational;
    LOG(ERROR) << "no row was deleted, as the source could not be synced: "
               << found->deletion;
  }
  if (!found->repair.ok()) {
    status |= kFsckOperational;
    LOG(ERROR) << "nothing was repaired: " << found->repair;
  }
  if (found->repaired != found->differences) {
    status |= kFsckUncorrected;
    absl::FPrintF(stderr, "fsck.dcfs: %s\n", CuresOf(*found, what));
  }
  return status;
}

}  // namespace

bool IsFsckHelperName(std::string_view name) { return name == kFsckHelperName; }

int CombineFsckStatus(int a, int b) { return a | b; }

absl::StatusOr<FsckArgs> ParseFsckArgs(std::span<const std::string> args) {
  FsckArgs parsed;
  bool repair = false;
  bool report_only = false;
  bool have_device = false;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string &arg = args[i];
    if (arg == "-V") {
      parsed.version = true;
    } else if (arg == "-o") {
      if (i + 1 >= args.size()) {
        return InvalidArgumentErrorBuilder() << "-o needs its options";
      }
      parsed.options = args[++i];
    } else if (arg == "--with-source") {
      parsed.with_source = true;
    } else if (arg == "-n") {
      report_only = true;
      parsed.backing_flags.push_back(arg);
    } else if (IsRepairFlag(arg)) {
      repair = true;
      parsed.backing_flags.push_back(arg);
    } else if (arg.size() > 1 && arg[0] == '-') {
      parsed.backing_flags.push_back(arg);  // -f, -C3, -T, ...: the backing's
    } else if (have_device) {
      return InvalidArgumentErrorBuilder()
             << "fsck.dcfs checks one device at a time, not " << arg << " too";
    } else {
      parsed.device = arg;
      have_device = true;
    }
  }
  if (!have_device && !parsed.version) {
    return InvalidArgumentErrorBuilder() << "a device to check is needed";
  }
  // fsck(8) never changes what -n told it not to.
  parsed.mode = repair && !report_only ? FsckMode::kRepair : FsckMode::kReport;
  RETURN_IF_ERROR(RefuseAutomaticRepairFromSource(parsed));
  return parsed;
}

namespace {

// Whether the disk of the cache database at the canonical path `canonical`
// failed since the last boot, as the run that it ended recorded.
absl::StatusOr<bool> DiskFailedThisBoot(std::string_view canonical) {
  absl::StatusOr<FileDescriptor> lock_dir =
      BackingOpenat(DirFd::kCwd, kDaemonLockDir, O_PATH | O_DIRECTORY);
  // No dcfs has run on this boot.
  if (StatusToErrno(lock_dir.status()) == ENOENT) return false;
  RETURN_IF_ERROR(lock_dir.status());
  ASSIGN_OR_RETURN(std::optional<CacheFailure> failure,
                   CacheFailureRecord(*std::move(lock_dir), canonical).Read());
  return failure.has_value();
}

// A cache database held by CheckAndHold for --with-source: its instance lock
// and the canonical path read from the locked descriptor.
struct HeldCache {
  InstanceLock lock;
  std::string canonical;
};

// Reports a corrupt cache database at `canonical` (`shown` for messages) and,
// in kRepair mode, deletes the real files unless an earlier mount still lives
// or `canonical` no longer names `locked`.
CacheReport ReportCorrupt(const std::string &canonical, std::string_view shown,
                          const FileDescriptor &locked, std::string_view detail,
                          FsckMode mode) {
  CacheReport report;
  if (mode == FsckMode::kReport) {
    report.status = kFsckUncorrected;
    report.lines.push_back(absl::StrCat(
        "the cache database ", shown, " is corrupt (", detail, "); ",
        kUnmountBeforeDeleting,
        ", then fsck -y (or -a) deletes it, and the next mount starts cold"));
    return report;
  }
  if (std::string why = WhyNotDeleted(canonical); !why.empty()) {
    report.status = kFsckUncorrected;
    report.lines.push_back(
        absl::StrCat("the cache database ", shown, " is corrupt (", detail,
                     ") but not deleted: ", why, "; ", kUnmountBeforeDeleting,
                     ", then check it again"));
    return report;
  }
  // A cache is rebuilt, not repaired: nothing in it is the only copy of
  // anything, but the record of its earlier mounts (WhyNotDeleted).
  if (absl::Status deleted = DeleteDatabase(canonical, locked); !deleted.ok()) {
    report.status = kFsckOperational;
    report.lines.push_back(absl::StrCat(
        "cannot delete the corrupt cache database ", shown, ": ", deleted));
    return report;
  }
  report.status = kFsckCorrected;
  report.lines.push_back(
      absl::StrCat("the cache database ", shown, " was corrupt (", detail,
                   "); deleted: the next mount starts cold"));
  return report;
}

// CheckCacheDatabase; `held` gets the lock and canonical path of a cache that
// is there and clean, so that no dcfs starts over it meanwhile.
CacheReport CheckAndHold(const std::string &path, FsckMode mode,
                         bool with_source, std::optional<HeldCache> &held) {
  CacheReport report;
  std::string shown = EscapeBytes(path);
  auto canonical_of = [](const FileDescriptor &fd) {
    return syscalls::readlink(ProcFdPath(fd));
  };
  absl::StatusOr<FileDescriptor> opened =
      BackingOpenat(DirFd::kCwd, path, O_RDWR);
  if (!opened.ok()) {
    if (StatusToErrno(opened.status()) == ENOENT) {
      ParentAndName start = SplitParentAndName(path);
      return CheckMissingCache(
          path, shown, start.name,
          BackingOpenat(DirFd::kCwd, start.parent, O_PATH | O_DIRECTORY),
          canonical_of);
    }
    return CannotOpen(shown, opened.status());
  }
  // The instance lock (dcfs/instance_lock.h): held while a daemon runs.
  // Reported, never waited for; held here until a rebuild is done.
  absl::StatusOr<std::optional<InstanceLock>> instance_lock =
      InstanceLock::TryAcquire(*std::move(opened));
  if (!instance_lock.ok() || !instance_lock->has_value()) {
    report.status = kFsckOperational;
    report.lines.push_back(
        instance_lock.ok()
            ? absl::StrCat("the cache database ", shown,
                           " is in use by a running dcfs: unmount the "
                           "filesystem before checking it")
            : absl::StrCat("cannot lock the cache database ", shown, ": ",
                           instance_lock.status()));
    return report;
  }

  // Take the canonical path from the locked descriptor (as main.cc does,
  // without realpath(3)) and use it for everything afterwards, so a symlink
  // changed meanwhile cannot send checks or deletions elsewhere.
  absl::StatusOr<std::string> canonical =
      canonical_of((*instance_lock)->file());
  if (!canonical.ok()) {
    report.status = kFsckOperational;
    report.lines.push_back(absl::StrCat("cannot name the cache database ",
                                        shown, ": ", canonical.status()));
    return report;
  }
  DisplayPaths paths = PathsForMessages(path, *canonical);

  // As a first start that is refused leaves it (RefuseFailedCache). SQLite
  // makes a new database of it, also with a -wal beside it.
  absl::StatusOr<struct stat> st = BackingFstat((*instance_lock)->file());
  if (st.ok() && st->st_size == 0) {
    report.lines.push_back(absl::StrCat("the cache database ", paths.shown,
                                        " is empty: the next mount starts "
                                        "cold"));
    return report;
  }

  // Not even a repair deletes it: a check may run by itself before a mount, and
  // what becomes of the cache is for the administrator to say.
  absl::StatusOr<bool> disk_failed = DiskFailedThisBoot(*canonical);
  if (!disk_failed.ok()) {
    report.status = kFsckOperational;
    report.lines.push_back(
        absl::StrCat("cannot tell whether the disk of the cache database ",
                     paths.shown, " failed: ", disk_failed.status()));
    return report;
  }
  if (*disk_failed) {
    report.status = kFsckUncorrected;
    report.lines.push_back(
        absl::StrCat("the cache database ", paths.shown,
                     " is left as it is: ", FailedCacheAdvice(paths.advice)));
    return report;
  }

  Finding found =
      Judge(*canonical, (*instance_lock)->file(),
            BackingOpenat(DirFd::kCwd, absl::StrCat(*canonical, "-wal"),
                          O_RDONLY | O_NOFOLLOW),
            with_source);
  switch (found.kind) {
    case Finding::Kind::kOk:
      report.lines = std::move(found.notes);
      report.lines.push_back(
          absl::StrCat("cache database ", paths.shown, ": clean"));
      held.emplace(HeldCache{.lock = std::move(**instance_lock),
                             .canonical = *std::move(canonical)});
      return report;
    case Finding::Kind::kKeep:
    case Finding::Kind::kLocked:
      report.status = kFsckOperational;
      report.lines.push_back(
          absl::StrCat("the cache database ", paths.shown, " ", found.detail));
      return report;
    case Finding::Kind::kUnread:
      report.status = kFsckOperational;
      report.lines.push_back(absl::StrCat(
          "the cache database ", paths.shown, " ", found.detail,
          "; it is not deleted: mend what kept it from being read and check it "
          "again, or ",
          DeleteDatabaseAdvice(paths.advice),
          ", which loses no file of the source"));
      return report;
    case Finding::Kind::kNewer:
      report.status = kFsckUncorrected;
      report.lines.push_back(absl::StrCat("the cache database ", paths.shown,
                                          " ", found.detail,
                                          DeleteDatabaseAdvice(paths.advice)));
      return report;
    case Finding::Kind::kCorrupt:
      break;
  }
  return ReportCorrupt(*canonical, paths.shown, (*instance_lock)->file(),
                       found.detail, mode);
}

}  // namespace

CacheReport CheckCacheDatabase(const std::string &path, FsckMode mode) {
  std::optional<HeldCache> until_checked;
  return CheckAndHold(path, mode, /*with_source=*/false, until_checked);
}

int FsckMain(std::span<const std::string> words) {
  // The program runs for this, and holds no lock.
  NoLockHeld().AssertMayWaitForDisk();
  absl::StatusOr<FsckArgs> args = ParseFsckArgs(words);
  if (!args.ok()) {
    LOG(ERROR) << args.status() << "; " << kUsage;
    return kFsckUsage;
  }
  if (args->version) {
    absl::PrintF("fsck.dcfs (dcfs %s)\n", kVersion);
    return kFsckOk;
  }

  // The line's dcfs options: -o, or the fstab line of the device.
  std::string options;
  if (args->options.has_value()) {
    options = *args->options;
  } else {
    absl::StatusOr<std::string> found = FstabOptions(args->device);
    if (!found.ok()) {
      LOG(ERROR) << found.status();
      return kFsckOperational;
    }
    options = *std::move(found);
  }
  absl::StatusOr<HelperOptions> split = ParseHelperOptionList(options);
  if (!split.ok()) {
    LOG(ERROR) << split.status();
    return kFsckOperational;
  }

  int status = kFsckOk;
  // 1. The backing filesystem.
  absl::PrintF("%s: dcfs serves a directory: there is no device to check\n",
               EscapeBytes(args->device));

  // 2. The cache database.
  if (!split->cache_db.has_value()) {
    LOG(ERROR) << "cache_db is not among the options, so there is no "
                  "cache database to check";
    return CombineFsckStatus(status, kFsckOperational);
  }
  std::optional<HeldCache> held;
  const CacheReport cache =
      CheckAndHold(*split->cache_db, args->mode, args->with_source, held);
  for (const std::string &line : cache.lines) {
    absl::FPrintF(cache.status == kFsckOk ? stdout : stderr, "fsck.dcfs: %s\n",
                  line);
  }
  status = CombineFsckStatus(status, cache.status);
  // 3. The cache against the source, under the cache's lock.
  if (args->with_source && held.has_value()) {
    status = CombineFsckStatus(
        status, ReportAgainstSource(
                    {.source = args->device,
                     .cache_db = held->canonical,
                     .mountpoints = split->mountpoints,
                     .repair = args->mode == FsckMode::kRepair},
                    PathsForMessages(*split->cache_db, held->canonical).shown,
                    held->lock.file()));
  }
  return status;
}

}  // namespace dcfs
