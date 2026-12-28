// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/fsck.h"

#include <fcntl.h>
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
#include "absl/container/fixed_array.h"
#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_builder.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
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
  enum class Kind { kOk, kCorrupt, kNewer, kLocked, kUnread } kind = Kind::kOk;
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

// Opens the database for a look (a check changes nothing: a repair deletes the
// whole thing) and looks: SQLite's integrity_check, the schema version, the
// flags, the dirty set.
Finding Inspect(const std::string &path) {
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
                       "dcfs and is not corrupt; use that dcfs; otherwise ",
                       DeleteDatabaseAdvice(EscapeBytes(path)))};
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

// Inspect; but if SQLite ran out of memory meanwhile, what it calls damage may
// be only that (OutOfMemoryWatch).
Finding InspectWithMemory(const std::string &path) {
  sqlite3::OutOfMemoryWatch watch;
  Finding found = Inspect(path);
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
              const absl::StatusOr<FileDescriptor> &wal) {
  Finding found = InspectWithMemory(path);
  if (found.kind != Finding::Kind::kCorrupt) return found;
  absl::Status read = ReadWhole(cache);
  if (wal.ok()) {
    read.Update(ReadWhole(*wal));
  } else if (StatusToErrno(wal.status()) != ENOENT) {
    read.Update(wal.status());
  }
  if (read.ok()) return InspectWithMemory(path);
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

// Deletes the cache database at `path`, whose lock the caller holds.
absl::Status DeleteDatabase(const std::string &path) {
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
int DeleteAfterStorageFailure(const std::string &path,
                              const absl::Status &failure) {
  std::string shown = EscapeBytes(path);
  LOG(ERROR) << "the disk of the cache database " << shown
             << " failed: " << failure;
  if (absl::Status deleted = DeleteDatabase(path); !deleted.ok()) {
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
int ReportAgainstSource(const SourceToCompare &what) {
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
    return DeleteAfterStorageFailure(what.cache_db, found->cache_storage);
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

// Whether the disk of the open cache database `cache` failed since the last
// boot, as the run that it ended recorded.
absl::StatusOr<bool> DiskFailedThisBoot(const FileDescriptor &cache) {
  absl::StatusOr<FileDescriptor> lock_dir =
      BackingOpenat(DirFd::kCwd, kDaemonLockDir, O_PATH | O_DIRECTORY);
  // No dcfs has run on this boot.
  if (StatusToErrno(lock_dir.status()) == ENOENT) return false;
  RETURN_IF_ERROR(lock_dir.status());
  ASSIGN_OR_RETURN(std::string canonical,
                   syscalls::readlink(ProcFdPath(cache)));
  ASSIGN_OR_RETURN(std::optional<CacheFailure> failure,
                   CacheFailureRecord(*std::move(lock_dir), canonical).Read());
  return failure.has_value();
}

// CheckCacheDatabase; `lock` gets the lock of a cache that is there and clean,
// so that no dcfs starts over it meanwhile.
CacheReport CheckAndHold(const std::string &path, FsckMode mode,
                         std::optional<InstanceLock> &lock) {
  CacheReport report;
  std::string shown = EscapeBytes(path);
  absl::StatusOr<FileDescriptor> opened =
      BackingOpenat(DirFd::kCwd, path, O_RDWR | O_NOFOLLOW);
  if (!opened.ok()) {
    if (StatusToErrno(opened.status()) == ENOENT) {
      report.lines.push_back(absl::StrCat("no cache database at ", shown,
                                          ": the next mount starts cold"));
      return report;
    }
    report.status = kFsckOperational;
    report.lines.push_back(absl::StrCat("cannot open the cache database ",
                                        shown, ": ", opened.status()));
    return report;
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

  // As a first start that is refused leaves it (RefuseFailedCache). SQLite
  // makes a new database of it, also with a -wal beside it.
  absl::StatusOr<struct stat> st = BackingFstat((*instance_lock)->file());
  if (st.ok() && st->st_size == 0) {
    report.lines.push_back(absl::StrCat("the cache database ", shown,
                                        " is empty: the next mount starts "
                                        "cold"));
    return report;
  }

  // Not even a repair deletes it: a check may run by itself before a mount, and
  // what becomes of the cache is for the administrator to say.
  absl::StatusOr<bool> disk_failed =
      DiskFailedThisBoot((*instance_lock)->file());
  if (!disk_failed.ok()) {
    report.status = kFsckOperational;
    report.lines.push_back(
        absl::StrCat("cannot tell whether the disk of the cache database ",
                     shown, " failed: ", disk_failed.status()));
    return report;
  }
  if (*disk_failed) {
    report.status = kFsckUncorrected;
    report.lines.push_back(
        absl::StrCat("the cache database ", shown,
                     " is left as it is: ", FailedCacheAdvice(shown)));
    return report;
  }

  Finding found = Judge(path, (*instance_lock)->file(),
                        BackingOpenat(DirFd::kCwd, absl::StrCat(path, "-wal"),
                                      O_RDONLY | O_NOFOLLOW));
  switch (found.kind) {
    case Finding::Kind::kOk:
      report.lines = std::move(found.notes);
      report.lines.push_back(absl::StrCat("cache database ", shown, ": clean"));
      lock = *std::move(instance_lock);
      return report;
    case Finding::Kind::kLocked:
      report.status = kFsckOperational;
      report.lines.push_back(
          absl::StrCat("the cache database ", shown, " ", found.detail));
      return report;
    case Finding::Kind::kUnread:
      report.status = kFsckOperational;
      report.lines.push_back(absl::StrCat(
          "the cache database ", shown, " ", found.detail,
          "; it is not deleted: mend what kept it from being read and check it "
          "again, or ",
          DeleteDatabaseAdvice(shown), ", which loses no file of the source"));
      return report;
    case Finding::Kind::kNewer:
      report.status = kFsckUncorrected;
      report.lines.push_back(
          absl::StrCat("the cache database ", shown, " ", found.detail));
      return report;
    case Finding::Kind::kCorrupt:
      break;
  }
  if (mode == FsckMode::kReport) {
    report.status = kFsckUncorrected;
    report.lines.push_back(absl::StrCat(
        "the cache database ", shown, " is corrupt (", found.detail, "); ",
        kUnmountBeforeDeleting,
        ", then fsck -y (or -a) deletes it, and the next mount starts cold"));
    return report;
  }
  if (std::string why = WhyNotDeleted(path); !why.empty()) {
    report.status = kFsckUncorrected;
    report.lines.push_back(
        absl::StrCat("the cache database ", shown, " is corrupt (",
                     found.detail, ") but not deleted: ", why, "; ",
                     kUnmountBeforeDeleting, ", then check it again"));
    return report;
  }
  // A cache is rebuilt, not repaired: nothing in it is the only copy of
  // anything, but the record of its earlier mounts (WhyNotDeleted).
  if (absl::Status deleted = DeleteDatabase(path); !deleted.ok()) {
    report.status = kFsckOperational;
    report.lines.push_back(
        absl::StrCat("cannot delete the corrupt cache database: ", deleted));
    return report;
  }
  report.status = kFsckCorrected;
  report.lines.push_back(
      absl::StrCat("the cache database ", shown, " was corrupt (", found.detail,
                   "); deleted: the next mount starts cold"));
  return report;
}

}  // namespace

CacheReport CheckCacheDatabase(const std::string &path, FsckMode mode) {
  std::optional<InstanceLock> until_checked;
  return CheckAndHold(path, mode, until_checked);
}

int FsckMain(std::span<const std::string> words) {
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
  const std::vector<std::string> option_list =
      absl::StrSplit(options, ',', absl::SkipEmpty());
  absl::StatusOr<HelperOptions> split = SplitHelperOptions(option_list);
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
  std::optional<InstanceLock> lock;
  const CacheReport cache = CheckAndHold(*split->cache_db, args->mode, lock);
  for (const std::string &line : cache.lines) {
    absl::FPrintF(cache.status == kFsckOk ? stdout : stderr, "fsck.dcfs: %s\n",
                  line);
  }
  status = CombineFsckStatus(status, cache.status);
  // 3. The cache against the source, under the cache's lock.
  if (args->with_source && lock.has_value()) {
    status = CombineFsckStatus(
        status,
        ReportAgainstSource({.source = args->device,
                             .cache_db = *split->cache_db,
                             .mountpoints = split->mountpoints,
                             .repair = args->mode == FsckMode::kRepair}));
  }
  return status;
}

}  // namespace dcfs
