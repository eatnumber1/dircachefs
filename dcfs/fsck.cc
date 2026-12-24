// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/fsck.h"

#include <fcntl.h>
// WIFEXITED and WEXITSTATUS: misc-include-cleaner
// attributes the POSIX macros to this C header (docs/style.md, "A POSIX
// macro").
// NOLINTNEXTLINE(modernize-deprecated-headers): the macros are defined here.
#include <stdlib.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/escape.h"
#include "dcfs/fd.h"
#include "dcfs/fusectl.h"
#include "dcfs/held_mounts.h"
#include "dcfs/instance_lock.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_dcfs.h"
#include "dcfs/sql_statements.h"
#include "dcfs/sqlite.h"
#include "dcfs/status.h"
#include "dcfs/subprocess.h"
#include "dcfs/version.h"
#include "sqlite3.h"

namespace dcfs {
namespace {

// findmnt(8) (util-linux) is run by this path; /bin is a symlink to /usr/bin
// on merged-usr systems.
constexpr char kFindmntProgram[] = "/bin/findmnt";
constexpr char kUsage[] =
    "usage: fsck.dcfs [-apynf] [-C[FD]] [-o OPTIONS] DEVICE";

// chosen: how many findings of one kind a line names. The rest are as corrupt.
constexpr size_t kMostNamed = 3;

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
  enum class Kind { kOk, kCorrupt, kNewer, kBusy } kind = Kind::kOk;
  std::string detail;                   // for kCorrupt, kNewer and kBusy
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

Finding Corrupt(std::string detail) {
  return Finding{.kind = Finding::Kind::kCorrupt, .detail = std::move(detail)};
}

// Where a lower layer's Status is itself the domain answer (fsck's findings),
// its message is the text of the finding.
std::string_view StatusToString(const absl::Status &status) {
  return status.message();
}

// Opens the database read-only (a check changes nothing: a repair deletes the
// whole thing) and looks: SQLite's integrity_check, the schema version, the
// flags, the dirty set.
Finding Inspect(const std::string &path) {
  absl::StatusOr<sqlite3::Connection> opened =
      sqlite3::ConnectionFactory{.path = path, .flags = SQLITE_OPEN_READONLY}
          .Open();
  if (!opened.ok()) {
    if (absl::IsUnavailable(opened.status())) {
      return Finding{.kind = Finding::Kind::kBusy,
                     .detail = absl::StrCat("is locked: ",
                                            StatusToString(opened.status()))};
    }
    return Corrupt(
        absl::StrCat("cannot be opened: ", StatusToString(opened.status())));
  }
  sqlite3::Connection &db = *opened;

  absl::StatusOr<std::vector<std::string>> integrity =
      FirstRows(db, "PRAGMA integrity_check", kMostNamed);
  if (!integrity.ok()) {
    return Corrupt(absl::StrCat("integrity_check failed: ",
                                StatusToString(integrity.status())));
  }
  if (integrity->size() != 1 || integrity->front() != "ok") {
    return Corrupt(absl::StrCat("integrity_check found: ",
                                absl::StrJoin(*integrity, "; ")));
  }

  absl::StatusOr<int64_t> version = GetSchemaVersion(db);
  if (!version.ok()) {
    return Corrupt(absl::StrCat("has no readable schema version: ",
                                StatusToString(version.status())));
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
  if (*version >= 1 && *version < kSchemaVersion) {
    // Nothing below is looked at: Migrate reads no more of such a cache, and
    // its schema need not have the tables and columns.
    return Finding{.kind = Finding::Kind::kOk,
                   .detail = "",
                   .notes = {absl::StrCat(
                       "the cache database has schema version ", *version,
                       ", older than this dcfs's ", kSchemaVersion,
                       ": the next mount starts it cold")}};
  }

  // The flags that are neither 0 nor 1, and the reasons (dirty.reason) of no
  // kind. PRAGMA integrity_check does not find them: most of the columns have
  // no CHECK, and those of the ones that do (dirty, held_inodes, xattrs)
  // SQLite leaves out of the schema it reads on a
  // read-only connection, which this is (sqlite3.c, sqlite3AddCheckConstraint:
  // sqlite3BtreeIsReadonly, SQLite 3.53.4).
  absl::StatusOr<std::vector<std::string>> flags =
      FirstRows(db, kSqlFsckDamagedFlags, kMostNamed);
  if (flags.ok() && !flags->empty()) {
    return Corrupt(absl::StrCat("holds a flag dcfs never writes: ",
                                absl::StrJoin(*flags, ", ")));
  }

  // One pass over the dirty set: how many rows, and the first few that name
  // an inode which does not exist.
  size_t dirty = 0;
  std::vector<std::string> missing;
  absl::Status read = [&]() -> absl::Status {
    ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                     db.Prepared(kSqlFsckInspectDirty));
    return stmt->ForEachRow([&](sqlite3::Statement &row) {
      ++dirty;
      if (row.Column<int>(1) != 0 && missing.size() < kMostNamed) {
        missing.push_back(row.Column<std::string>(0));
      }
      return absl::OkStatus();
    });
  }();
  if (!read.ok()) {
    return Corrupt(
        absl::StrCat("dirty set unreadable: ", StatusToString(read)));
  }
  if (!missing.empty()) {
    return Corrupt(
        absl::StrCat("the dirty set names inodes that do not exist (",
                     absl::StrJoin(missing, ", "), ")"));
  }
  absl::StatusOr<bool> clean = GetCleanShutdown(db);
  if (!clean.ok()) {
    return Corrupt(absl::StrCat("the clean-shutdown flag is unreadable: ",
                                StatusToString(clean.status())));
  }
  if (absl::Status source = GetSourceIdentity(db).status(); !source.ok()) {
    return Corrupt(absl::StrCat("the source's identity is unreadable: ",
                                StatusToString(source)));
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
    return Corrupt(
        absl::StrCat("held files unreadable: ", StatusToString(held)));
  }
  if (*clean && !writers.empty()) {
    return Corrupt(absl::StrCat(
        "marks a clean shutdown with ", writers.size(),
        " files held open for writing (a clean stop leaves none)"));
  }
  // Last, so that a table or column lost that a check above reads is named by
  // that check.
  if (!flags.ok()) {
    return Corrupt(
        absl::StrCat("flags unreadable: ", StatusToString(flags.status())));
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

// Why the corrupt database at `path` must not be deleted, a clause; empty if
// it may be. Its earlier mounts are judged where held_mounts can still be
// read: one that cannot be says nothing, and at a boot, when fsck(8) runs,
// no mount is left.
std::string WhyNotDeleted(const std::string &path) {
  absl::StatusOr<sqlite3::Connection> db =
      sqlite3::ConnectionFactory{.path = path, .flags = SQLITE_OPEN_READONLY}
          .Open();
  if (!db.ok()) {
    LOG(INFO) << "a corrupt cache's earlier mounts are not known: "
              << db.status();
    return "";
  }
  absl::StatusOr<std::vector<uint32_t>> held = HeldMountsOfThisBoot(*db);
  if (!held.ok()) {
    LOG(INFO) << "a corrupt cache's earlier mounts are not known: "
              << held.status();
    return "";
  }
  if (held->empty()) return "";
  // Only now: a boot's fsck may run before the kernel has fusectl.
  absl::StatusOr<FileDescriptor> fusectl = MountFusectl();
  if (!fusectl.ok()) {
    return absl::StrCat(
        "whether an earlier dcfs mount of it still lives is "
        "not known: ",
        fusectl.status());
  }
  std::vector<DeadConnection> live = LookAtHeldMounts(*held, *fusectl).live;
  return live.empty() ? "" : LiveMountsClause(live);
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
    } else if (arg == "-n") {
      report_only = true;
      parsed.backing_flags.push_back(arg);
    } else if (arg == "-a" || arg == "-p" || arg == "-y") {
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
  return parsed;
}

CacheReport CheckCacheDatabase(const std::string &path, FsckMode mode) {
  CacheReport report;
  const std::string shown = EscapeBytes(path);
  absl::StatusOr<FileDescriptor> opened =
      BackingOpenat(DirFd::Cwd(), path, O_RDWR | O_NOFOLLOW);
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

  Finding found = Inspect(path);
  switch (found.kind) {
    case Finding::Kind::kOk:
      report.lines = std::move(found.notes);
      report.lines.push_back(absl::StrCat("cache database ", shown, ": clean"));
      return report;
    case Finding::Kind::kBusy:
      report.status = kFsckOperational;
      report.lines.push_back(
          absl::StrCat("the cache database ", shown, " ", found.detail));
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
  for (const char *suffix : {"", "-wal", "-shm"}) {
    absl::Status removed =
        BackingUnlinkat(DirFd::Cwd(), absl::StrCat(path, suffix), 0);
    if (!removed.ok() && StatusToErrno(removed) != ENOENT) {
      report.status = kFsckOperational;
      report.lines.push_back(absl::StrCat("cannot delete the corrupt cache ",
                                          "database ", shown, suffix, ": ",
                                          removed));
      return report;
    }
  }
  report.status = kFsckCorrected;
  report.lines.push_back(
      absl::StrCat("the cache database ", shown, " was corrupt (", found.detail,
                   "); deleted: the next mount starts cold"));
  return report;
}

int FsckMain(std::span<const std::string> words) {
  absl::StatusOr<FsckArgs> args = ParseFsckArgs(words);
  if (!args.ok()) {
    LOG(ERROR) << args.status() << "; " << kUsage;
    return kFsckUsage;
  }
  if (args->version) {
    std::cout << "fsck.dcfs (dcfs " << kVersion << ")" << '\n';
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
  std::cout << EscapeBytes(args->device)
            << ": dcfs serves a directory: there is no device to check" << '\n';

  // 2. The cache database.
  if (!split->cache_db.has_value()) {
    LOG(ERROR) << "dcfs.cache_db is not among the options, so there is no "
                  "cache database to check";
    return CombineFsckStatus(status, kFsckOperational);
  }
  const CacheReport cache = CheckCacheDatabase(*split->cache_db, args->mode);
  for (const std::string &line : cache.lines) {
    (cache.status == kFsckOk ? std::cout : std::cerr)
        << "fsck.dcfs: " << line << '\n';
  }
  return CombineFsckStatus(status, cache.status);
}

}  // namespace dcfs
