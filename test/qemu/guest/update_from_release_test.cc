// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An update from a release (row F3100): the released program fills a cache of a
// source in this guest, and this build starts over that cache. No row is lost,
// the dirty ones included, every object gets the nodeid and generation that it
// has in a cache made anew, and what is served is what the source has.
// schema_steps_test has the steps over rows of its own; here the rows are what
// a daemon of the release leaves, after an orderly stop and after a crash.
#include <fcntl.h>
#include <linux/btrfs.h>
#include <sys/stat.h>  // IWYU pragma: keep (struct stat)

#include <array>
#include <cerrno>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/container/btree_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/ioctl_requests.h"  // IWYU pragma: keep
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "dcfs/handle_identity.h"
#include "dcfs/migrate.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/guest/dcfs_mount.h"
#include "test/qemu/guest/exported_handle.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::IsEmpty;
using ::testing::IsSupersetOf;
using ::testing::MatchesRegex;
using ::testing::Not;

constexpr std::string_view kXattr = "user.kept";
constexpr std::string_view kDirectory = "/d";
constexpr std::string_view kMountpoint = "/mp";  // of the mountpoints option
constexpr std::string_view kSubvolume = "/subvolume";
constexpr size_t kMostValue = 64;  // chosen: more than any here has
constexpr mode_t kChangedMode = 0640;

// The rows of each table, each its cells as SQL literals.
using Tables = absl::btree_map<std::string, std::vector<std::string>>;

absl::StatusOr<sqlite3::Connection> Open(const std::string &path) {
  return sqlite3::ConnectionFactory{.path = path}.Open();
}

// What `sql`, which has one column, returns.
absl::StatusOr<std::vector<std::string>> Query(sqlite3::Connection &db,
                                               std::string_view sql) {
  std::vector<std::string> values;
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, db.Prepared(sql));
  RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
    values.push_back(row.Column<std::string>(0));
    return absl::OkStatus();
  }));
  return values;
}

// The columns of each table of `db`, but for the version, which an update
// changes.
absl::StatusOr<Tables> ColumnsOf(sqlite3::Connection &db) {
  Tables columns;
  ASSIGN_OR_RETURN(
      std::vector<std::string> tables,
      Query(db, "SELECT name FROM sqlite_schema WHERE type = 'table'"));
  for (const std::string &table : tables) {
    ASSIGN_OR_RETURN(columns[table],
                     Query(db, absl::StrCat("SELECT name FROM "
                                            "pragma_table_info('",
                                            table,
                                            "') WHERE name <> "
                                            "'schema_version'")));
  }
  return columns;
}

absl::StatusOr<Tables> RowsOf(sqlite3::Connection &db, const Tables &columns) {
  Tables rows;
  for (const auto &[table, names] : columns) {
    std::string cells = absl::StrJoin(
        names, ", ",
        [](std::string *absl_nonnull out, const std::string &name) {
          absl::StrAppend(out, "quote(\"", name, "\")");
        });
    ASSIGN_OR_RETURN(rows[table],
                     Query(db, absl::StrCat("SELECT concat_ws('|', ", cells,
                                            ") FROM ", table, " ORDER BY 1")));
  }
  return rows;
}

// What an update may not change of a cache, whatever it reads again.
struct Kept {
  std::vector<std::string> objects;
  std::vector<std::string> names;
  std::vector<std::string> absences;
  std::vector<std::string> subvolumes;
  std::vector<std::string> dirty;
};

// The nodeid that this build gives the object whose row has the id `column`.
std::string NodeidOf(std::string_view column) {
  return absl::StrCat("(SELECT CASE n.id WHEN 1 THEN 1 ELSE n.backing_ino + ",
                      kDerivedNodeidBase,
                      " END FROM inodes AS n WHERE n.id = ", column, ")");
}

// Each object by the nodeid that this build gives it, whatever it has.
absl::StatusOr<Kept> KeptOf(const std::string &path) {
  ASSIGN_OR_RETURN(sqlite3::Connection db, Open(path));
  Kept kept;
  ASSIGN_OR_RETURN(
      kept.objects,
      Query(db, absl::StrCat("SELECT concat_ws('|', ", NodeidOf("i.id"),
                             ", backing_ino, backing_gen, handle_type, "
                             "hex(handle)) FROM inodes AS i")));
  ASSIGN_OR_RETURN(
      kept.names,
      Query(db, absl::StrCat("SELECT concat_ws('|', ", NodeidOf("parent"),
                             ", hex(name), ", NodeidOf("inode"),
                             ") FROM dentries WHERE state = 'present'")));
  ASSIGN_OR_RETURN(
      kept.absences,
      Query(db, absl::StrCat("SELECT concat_ws('|', ", NodeidOf("parent"),
                             ", hex(name)) FROM dentries "
                             "WHERE state = 'absent'")));
  ASSIGN_OR_RETURN(
      kept.subvolumes,
      Query(db, absl::StrCat("SELECT concat_ws('|', ", NodeidOf("parent"),
                             ", hex(name), id, fuse_gen) FROM subvolumes")));
  ASSIGN_OR_RETURN(kept.dirty,
                   Query(db, absl::StrCat("SELECT concat(", NodeidOf("d.inode"),
                                          ") FROM dirty AS d")));
  RETURN_IF_ERROR(db.Close());
  return kept;
}

// Each path below `root`, relative to it, but for what is below a name that
// dcfs shows as an empty directory of its own.
absl::StatusOr<std::vector<std::string>> PathsBelow(const std::string &root) {
  ASSIGN_OR_RETURN(std::vector<std::string> names, ListDirectory(root));
  std::vector<std::string> paths;
  paths.reserve(names.size());
  for (const std::string &name : names) {
    paths.push_back(absl::StrCat("/", name));
  }
  ASSIGN_OR_RETURN(std::vector<std::string> below,
                   ListTree(absl::StrCat(root, kDirectory)));
  for (const std::string &path : below) {
    paths.push_back(path.substr(root.size()));
  }
  return paths;
}

// The nodeid and generation of each object that the dcfs mount at `mnt` serves,
// as the kernel has them: the file handle that it makes of them.
absl::StatusOr<std::vector<std::string>> HandlesOf(const std::string &mnt) {
  ASSIGN_OR_RETURN(std::vector<std::string> paths, PathsBelow(mnt));
  std::vector<std::string> handles;
  for (const std::string &path : paths) {
    ASSIGN_OR_RETURN(ExportedHandle handle,
                     ExportedHandle::Of(absl::StrCat(mnt, path)));
    std::string line = absl::StrCat(path, " ", handle.type());
    for (size_t i = 0; i < handle.bytes(); ++i) {
      absl::StrAppend(&line, " ", handle.Field(i, 1));
    }
    handles.push_back(line);
  }
  return handles;
}

// What a program sees of every object below `root` that is not dcfs's own, but
// its access time, which dcfs keeps for itself where it answers a listing.
absl::StatusOr<std::string> Shown(const std::string &root) {
  ASSIGN_OR_RETURN(std::vector<std::string> paths, PathsBelow(root));
  std::string shown;
  for (const std::string &name : paths) {
    if (name == kMountpoint || name == kSubvolume) continue;
    std::string path = absl::StrCat(root, name);
    ASSIGN_OR_RETURN(struct stat st,
                     BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW));
    absl::StrAppend(&shown, absl::CHexEscape(name), " ", st.st_ino, " ",
                    absl::Hex(st.st_mode), " ", st.st_nlink, " ", st.st_uid,
                    ":", st.st_gid, " ", st.st_rdev, " ", st.st_size, " ",
                    st.st_mtim.tv_sec, ".", st.st_mtim.tv_nsec, " ",
                    st.st_ctim.tv_sec, ".", st.st_ctim.tv_nsec);
    std::array<char, kMostValue> value{};
    if (S_ISLNK(st.st_mode)) {
      ASSIGN_OR_RETURN(
          size_t size,
          BackingReadlinkat(DirFd::kCwd, path, value.data(), value.size()));
      absl::StrAppend(&shown, " -> ", std::string_view(value.data(), size));
    } else if (S_ISREG(st.st_mode) || S_ISDIR(st.st_mode)) {
      absl::StatusOr<size_t> size =
          BackingGetxattr(path, kXattr, value.data(), value.size());
      absl::StrAppend(&shown, " ",
                      size.ok() ? std::string_view(value.data(), *size)
                                : absl::StrCat(StatusToErrno(size.status())));
    }
    if (S_ISREG(st.st_mode)) {
      ASSIGN_OR_RETURN(std::string contents, ReadFileToString(path));
      absl::StrAppend(&shown, " ", contents);
    }
    absl::StrAppend(&shown, "\n");
  }
  return shown;
}

// An empty subvolume `name` in the directory `dir`, which rmdir(2) removes.
absl::Status MakeSubvolume(const std::string &dir, std::string_view name) {
  struct btrfs_ioctl_vol_args args = {};
  name.copy(args.name, sizeof(args.name) - 1);
  ASSIGN_OR_RETURN(FileDescriptor at,
                   BackingOpenat(DirFd::kCwd, dir, O_RDONLY | O_DIRECTORY));
  return BackingIoctl<BTRFS_IOC_SUBVOL_CREATE>(at, &args).status();
}

// A release whose caches this build updates.
struct Release {
  std::string_view name;     // the test case's
  std::string_view version;  // the directory of its program
  int schema;
  std::string_view option_prefix;
  // How its cache records the names of the mountpoints option: v0.3.0 by an id
  // that only its second start finds, a later one as paths.
  std::string_view closed_mountpoints;
};
constexpr std::array<Release, 2> kReleases = {{
    {.name = "V030",
     .version = "v0.3.0",
     .schema = 21,
     .option_prefix = "dcfs.",
     .closed_mountpoints = "[0-9]+"},
    {.name = "V040",
     .version = "v0.4.0",
     .schema = 22,
     .option_prefix = "",
     .closed_mountpoints = "/mp/"},
}};

// The source is a directory of the guest's first disk, an ext4, or a btrfs of
// its own, which has a subvolume.
enum class On { kExt4, kBtrfs };
enum class End { kStop, kCrash };

class UpdateFromReleaseTest
    : public ::testing::TestWithParam<std::tuple<Release, On, End>> {
 protected:
  void SetUp() override {
    // No sync point of a daemon's own empties the dirty set.
    ASSERT_OK_AND_ASSIGN(QuietWriteback quiet, QuietWriteback::Pin());
    quiet_.emplace(std::move(quiet));
    for (const std::string &dir : {source_, mnt_}) {
      ASSERT_THAT(Mkdir(dir), IsOk());
    }
    if (OnBtrfs()) {
      ASSERT_THAT(BackingMount("/dev/vdc", source_, "btrfs", 0, nullptr),
                  IsOk());
      mounted_ = true;
    }
    for (std::string_view dir :
         {kDirectory, std::string_view("/d/sub"), kMountpoint}) {
      ASSERT_THAT(Mkdir(absl::StrCat(source_, dir)), IsOk());
    }
    for (std::string_view file :
         {"/d/read", "/d/changed", "/d/sub/moved", "/d/removed", "/d/written",
          "/d/held", "/d/\xff\n"}) {
      ASSERT_THAT(WriteFile(absl::StrCat(source_, file), "first"), IsOk());
    }
    ASSERT_THAT(BackingSetxattr(absl::StrCat(source_, "/d/read"), kXattr,
                                BlobOf("value"), 0),
                IsOk());
    ASSERT_THAT(BackingLinkat(DirFd::kCwd, absl::StrCat(source_, "/d/read"),
                              DirFd::kCwd, absl::StrCat(source_, "/linked"), 0),
                IsOk());
    ASSERT_THAT(BackingSymlinkat("read", DirFd::kCwd,
                                 absl::StrCat(source_, "/d/symlink")),
                IsOk());
    ASSERT_THAT(BackingMknodat(DirFd::kCwd, absl::StrCat(source_, "/d/fifo"),
                               S_IFIFO | kChangedMode, 0),
                IsOk());
    if (OnBtrfs()) {
      ASSERT_THAT(MakeSubvolume(source_, kSubvolume.substr(1)), IsOk());
    }
  }

  void TearDown() override {
    daemon_.reset();
    for (std::string_view name :
         {kDirectory, kMountpoint, kSubvolume, std::string_view("/linked")}) {
      RemoveAll(absl::StrCat(source_, name));
    }
    if (mounted_) EXPECT_THAT(BackingUmount2(source_, 0), IsOk());
    for (const std::string &path :
         {source_, mnt_, cache_, absl::StrCat(cache_, "-wal"),
          absl::StrCat(cache_, "-shm"), absl::StrCat(cache_, "-recorded"),
          copy_, absl::StrCat(copy_, "-wal"), absl::StrCat(copy_, "-shm")}) {
      RemoveAll(path);
    }
  }

  static const Release &Released() { return std::get<0>(GetParam()); }
  static bool OnBtrfs() { return std::get<1>(GetParam()) == On::kBtrfs; }
  static bool Crashes() { return std::get<2>(GetParam()) == End::kCrash; }

  // The options are spelled as the release reads them, not as this build does.
  absl::Status StartReleased() {
    std::string_view prefix = Released().option_prefix;
    ASSIGN_OR_RETURN(
        daemon_,
        DaemonMount::Start(
            {.program = absl::StrCat("/test/data/released_dcfs/",
                                     Released().version, "/mount.dcfs"),
             .argv = {"mount.dcfs", "-o",
                      absl::StrCat(prefix, "cache_db=", cache_, ",", prefix,
                                   "foreground,", prefix, "mountpoints=mp"),
                      source_, mnt_},
             .type = "fuse.dcfs",
             .mountpoint = mnt_}));
    return absl::OkStatus();
  }
  absl::Status StartThisBuild() {
    ASSIGN_OR_RETURN(daemon_, StartDcfsMount({.source = source_,
                                              .mountpoint = mnt_,
                                              .cache_db = cache_,
                                              .flags = {"mountpoints=mp"}}));
    return absl::OkStatus();
  }

  // Reads everything through the release, then changes some of it.
  absl::Status UseReleased() {
    RETURN_IF_ERROR(Shown(mnt_).status());
    std::string d = absl::StrCat(mnt_, "/d");
    if (BackingFstatat(DirFd::kCwd, absl::StrCat(d, "/absent")).ok()) {
      return InternalErrorBuilder() << "a name that is not there was found";
    }
    RETURN_IF_ERROR(BackingFchmodat(DirFd::kCwd, absl::StrCat(d, "/changed"),
                                    kChangedMode, 0));
    RETURN_IF_ERROR(BackingSetxattr(absl::StrCat(d, "/changed"), kXattr,
                                    BlobOf("later"), 0));
    RETURN_IF_ERROR(WriteFile(absl::StrCat(d, "/written"), "second, longer"));
    RETURN_IF_ERROR(WriteFile(absl::StrCat(d, "/created"), "new"));
    RETURN_IF_ERROR(BackingRenameat2(DirFd::kCwd, absl::StrCat(d, "/sub/moved"),
                                     DirFd::kCwd, absl::StrCat(d, "/arrived"),
                                     0));
    RETURN_IF_ERROR(
        BackingUnlinkat(DirFd::kCwd, absl::StrCat(d, "/removed"), 0));
    return Shown(mnt_).status();
  }

  // Ends the release's daemon: a crash with a file open that was written to, of
  // which its cache then knows only that.
  absl::Status EndReleased() {
    if (!Crashes()) {
      RETURN_IF_ERROR(daemon_->Unmount());
      daemon_.reset();
      return absl::OkStatus();
    }
    ASSIGN_OR_RETURN(FileDescriptor held,
                     BackingOpenat(DirFd::kCwd, absl::StrCat(mnt_, "/d/held"),
                                   O_WRONLY | O_APPEND));
    constexpr std::string_view kMore = " and more";
    RETURN_IF_ERROR(BackingWrite(held, kMore.data(), kMore.size()).status());
    RETURN_IF_ERROR(daemon_->Kill());
    RETURN_IF_ERROR(daemon_->Reap().status());
    daemon_.reset();
    // The dead mount answers it so.
    RETURN_IF_ERROR(OkIfErrno(held.Close(), ENOTCONN));
    return BackingUmount2(mnt_, 0);
  }

  std::string source_ = absl::StrCat(TestTmp(), "/source");
  std::string mnt_ = absl::StrCat(TestTmp(), "/served");
  std::string cache_ = absl::StrCat(TestTmp(), "/update.db");
  std::string copy_ = absl::StrCat(TestTmp(), "/copy.db");
  std::optional<QuietWriteback> quiet_;
  absl_nullable std::unique_ptr<DaemonMount> daemon_;
  bool mounted_ = false;
};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(UpdateFromReleaseTest, NothingOfTheCacheIsLost) {
  // Two runs: only the second start finds the row of the mountpoints option's
  // name (Release::closed_mountpoints).
  ASSERT_THAT(StartReleased(), IsOk());
  ASSERT_THAT(Shown(mnt_), IsOk());
  ASSERT_THAT(daemon_->Unmount(), IsOk());
  ASSERT_THAT(StartReleased(), IsOk());
  ASSERT_THAT(UseReleased(), IsOk());
  ASSERT_THAT(EndReleased(), IsOk());

  // The steps alone, over a copy, as for a source whose handles hold no inode
  // number: every row of every table is as it was.
  // A crash leaves some of them in the write-ahead log.
  std::vector<std::string> suffixes = {""};
  if (Crashes()) suffixes.emplace_back("-wal");
  for (const std::string &suffix : suffixes) {
    ASSERT_OK_AND_ASSIGN(std::string bytes,
                         ReadFileToString(absl::StrCat(cache_, suffix)));
    ASSERT_THAT(WriteFile(absl::StrCat(copy_, suffix), bytes), IsOk());
  }
  ASSERT_OK_AND_ASSIGN(Kept released, KeptOf(copy_));
  ASSERT_THAT(released.absences, Not(IsEmpty()));
  {
    ASSERT_OK_AND_ASSIGN(sqlite3::Connection db, Open(copy_));
    ASSERT_THAT(GetSchemaVersion(db), IsOkAndHolds(Released().schema));
    ASSERT_THAT(GetClosedMountpoints(db),
                IsOkAndHolds(MatchesRegex(Released().closed_mountpoints)));
    ASSERT_OK_AND_ASSIGN(Tables columns, ColumnsOf(db));
    ASSERT_OK_AND_ASSIGN(Tables before, RowsOf(db, columns));
    std::vector<std::string> filled = {
        "cache_state", "inodes", "dentries", "directories",
        "symlinks",    "xattrs", "dirty",    "sqlite_sequence"};
    if (Crashes()) {
      filled.insert(filled.end(), {"held_inodes", "held_mounts"});
    }
    if (OnBtrfs()) filled.emplace_back("subvolumes");
    for (const std::string &table : filled) {
      EXPECT_THAT(before[table], Not(IsEmpty())) << table;
    }
    ASSERT_THAT(TakeSchemaSteps(db, Released().schema, kSchemaSteps), IsOk());
    ASSERT_THAT(GetSchemaVersion(db), IsOkAndHolds(kSchemaVersion));
    ASSERT_OK_AND_ASSIGN(Tables after, RowsOf(db, columns));
    EXPECT_EQ(after, before);
  }

  // A whole start over the cache itself.
  ASSERT_THAT(StartThisBuild(), IsOk());
  ASSERT_OK_AND_ASSIGN(std::vector<std::string> handles, HandlesOf(mnt_));
  ASSERT_OK_AND_ASSIGN(std::string native, Shown(source_));
  ASSERT_OK_AND_ASSIGN(std::string served, Shown(mnt_));
  ExpectSameAsBacking(native, served);
  ASSERT_THAT(daemon_->Unmount(), IsOk());
  daemon_.reset();
  ASSERT_OK_AND_ASSIGN(Kept updated, KeptOf(cache_));
  EXPECT_THAT(updated.objects, IsSupersetOf(released.objects));
  EXPECT_THAT(updated.names, IsSupersetOf(released.names));
  // A start after a crash doubts the names that the crashed run took away: they
  // may be back, had the machine crashed too.
  if (!Crashes()) {
    EXPECT_THAT(updated.absences, IsSupersetOf(released.absences));
  }
  EXPECT_THAT(updated.subvolumes, IsSupersetOf(released.subvolumes));
  EXPECT_THAT(updated.dirty, IsSupersetOf(released.dirty));

  // The release's own handles end here, and these do not with the next cache.
  for (std::string_view suffix : {"", "-wal", "-shm"}) {
    RemoveAll(absl::StrCat(cache_, suffix));
  }
  ASSERT_THAT(StartThisBuild(), IsOk());
  EXPECT_THAT(HandlesOf(mnt_), IsOkAndHolds(handles));
  ASSERT_THAT(daemon_->Unmount(), IsOk());
  daemon_.reset();
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Releases, UpdateFromReleaseTest,
    ::testing::Combine(::testing::ValuesIn(kReleases),
                       ::testing::Values(On::kExt4, On::kBtrfs),
                       ::testing::Values(End::kStop, End::kCrash)),
    [](const ::testing::TestParamInfo<UpdateFromReleaseTest::ParamType> &test) {
      return absl::StrCat(
          std::get<0>(test.param).name,
          std::get<1>(test.param) == On::kExt4 ? "Ext4" : "Btrfs",
          std::get<2>(test.param) == End::kStop ? "AfterAStop" : "AfterACrash");
    });

}  // namespace
}  // namespace dcfs
