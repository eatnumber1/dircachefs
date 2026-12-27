// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/fsck_source.h"

#include <fcntl.h>
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_set.h"
#include "absl/container/fixed_array.h"
#include "absl/container/flat_hash_set.h"
#include "absl/functional/function_ref.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/fusectl.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/clone_source.h"
#include "dcfs/context.h"
#include "dcfs/device_id.h"
#include "dcfs/file_handle.h"
#include "dcfs/held_mounts.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/mountpoints.h"
#include "dcfs/mounts_below.h"
#include "dcfs/sql_statements.h"
#include "dcfs/sqlite.h"
#include "dcfs/subvolume.h"
#include "dcfs/time_convert.h"
#include "sqlite3.h"

namespace dcfs {
namespace {

// What the cache stores of an object's attributes, as backing.cc's.
constexpr unsigned int kAttrMask = STATX_BASIC_STATS | STATX_BTIME;

// chosen: a typical directory's names in one or two calls, as backing.cc's.
constexpr size_t kDirentBufferBytes = size_t{64} * 1024;

struct ListedName {
  uint64_t ino = 0;
  std::string name;
};

// A directory that was found and is still to be read.
struct DirectoryToRead {
  FileHandle handle;
  std::string path;
  // Its row, unless the names in it are not compared.
  std::optional<InodeId> row = std::nullopt;
};

// All names of `dir`, in the order of their inode numbers, in which most
// filesystems have the inodes on the disk (ProbeNames in backing.cc).
absl::StatusOr<std::vector<ListedName>> ReadNames(const FileDescriptor &dir) {
  std::vector<ListedName> names;
  absl::FixedArray<uint64_t> buffer(kDirentBufferBytes / sizeof(uint64_t));
  std::span<uint64_t> room(buffer);
  for (ssize_t got = 1; got > 0;) {
    ASSIGN_OR_RETURN(got,
                     BackingGetdents64(dir, room.data(), room.size_bytes()));
    RETURN_IF_ERROR(ForEachDirent(
        SpanOf(reinterpret_cast<const char *>(room.data()),
               static_cast<size_t>(got)),
        [&](uint64_t ino, std::string_view name) {
          names.push_back({.ino = ino, .name = std::string(name)});
        }));
  }
  absl::c_sort(names, [](const ListedName &a, const ListedName &b) {
    return std::pair(a.ino, std::string_view(a.name)) <
           std::pair(b.ino, std::string_view(b.name));
  });
  return names;
}

// The target of the symlink `link`, of `size` bytes.
absl::StatusOr<std::string> TargetOf(const FileDescriptor &link,
                                     uint64_t size) {
  // One more, so that a full buffer shows a target that is longer.
  absl::FixedArray<char> buffer(size + 1);
  ASSIGN_OR_RETURN(size_t length,
                   BackingReadlinkat(link, "", buffer.data(), buffer.size()));
  return std::string(buffer.data(), length);
}

// What stands at a boundary (IsBoundary), as the cache would name its stub:
// nullopt for one that has no identity of its own, a snapshot's placeholder.
absl::StatusOr<std::optional<InodeId>> StubAt(
    const BackingFilesystem &filesystem, const FileDescriptor &fd,
    const struct statx &stx) {
  if (filesystem.empty_subvolume_dir_ino == stx.stx_ino) return std::nullopt;
  ASSIGN_OR_RETURN(SubvolumeInfo info, GetSubvolumeInfo(fd));
  ASSIGN_OR_RETURN(SubvolumeIdentity identity, DeriveSubvolumeIdentity(info));
  return std::optional<InodeId>(StubId(identity));
}

// The fields of `cached` that `now` has otherwise, "mode 0644, not 0600" with
// commas between: empty if there is none.
std::string AttributesThatDiffer(const CachedAttr &cached,
                                 const struct statx &now) {
  std::string all;
  auto field = [&](std::string_view name, const auto &was, const auto &is) {
    if (was == is) return;
    absl::StrAppend(&all, all.empty() ? "" : ", ", name, " ", was, ", not ",
                    is);
  };
  const StatFields &st = cached.st;
  field("mode", absl::StrFormat("0%o", st.st_mode),
        absl::StrFormat("0%o", now.stx_mode));
  field("uid", st.st_uid, now.stx_uid);
  field("gid", st.st_gid, now.stx_gid);
  field("link count", st.st_nlink, now.stx_nlink);
  field("size", static_cast<uint64_t>(st.st_size), now.stx_size);
  field("device number", st.st_rdev,
        makedev(now.stx_rdev_major, now.stx_rdev_minor));
  RawTimes raw = RawTimesOf(now);
  auto time_field = [&](std::string_view name, absl::Time was,
                        const struct timespec &is) {
    absl::StatusOr<absl::Time> time = FromTimespec(is);
    field(name, FormatTimeOf(was),
          time.ok() ? FormatTimeOf(*time)
                    : absl::StrCat("a time (", time.status(), ")"));
  };
  if (cached.times.has_value()) {
    time_field("mtime", cached.times->mtime, raw.mtime);
    time_field("ctime", cached.times->ctime, raw.ctime);
  }
  return all;
}

// What `status` says, in one line.
std::string_view StatusToString(const absl::Status &status) {
  std::string_view message = status.message();
  return message.substr(0, message.find('\n'));
}

// What the next start does with the cache before it serves it.
struct NextStart {
  // It carries the dirty rows as they are (StartRun).
  bool trusts_dirty_rows = false;
  // mountpoints=. It makes one that the cache has as absent unknown
  // (NoteMountpoints).
  absl::btree_set<std::string> mountpoints;
  // The rows of which it forgets all that can change, because of these names
  // (ForgetForMountpoints).
  absl::btree_set<InodeId> forgotten;
};

class Comparison {
 public:
  Comparison(Context &ctx, const FileDescriptor &source, NextStart next,
             absl::FunctionRef<void(std::string_view)> say)
      : ctx_(ctx), source_(source), next_(std::move(next)), say_(say) {}

  // Compares the tree whose root `root` is, at `path`.
  absl::StatusOr<SourceComparison> Run(const FileHandle &root,
                                       const std::string &path);

 private:
  // Failures of the cache are returned, of the source are said and counted
  // (Unread): what they hide may be all that is wrong with it.
  absl::Status ReadDirectory(DirectoryToRead dir);
  absl::Status CompareName(const DirectoryToRead &dir, const FileDescriptor &fd,
                           const struct statx &dir_stx,
                           const std::string &name);
  absl::Status CompareWhatIsThere(const DirectoryToRead &dir,
                                  const std::string &name,
                                  const std::string &path,
                                  const FileDescriptor &fd,
                                  const struct statx &stx);
  absl::Status CompareBoundary(const DirectoryToRead &dir,
                               const std::string &name, const std::string &path,
                               const FileDescriptor &fd,
                               const struct statx &stx);
  // The cache has `name` of `dir`, at `path`, as absent, and it is there.
  void DiffersFromAbsent(InodeId dir, const std::string &name,
                         std::string_view path);
  // What the cache has at `name` of `dir`, where the object of `row` is.
  absl::Status CompareNamedRow(InodeId dir, const std::string &name,
                               const std::string &path,
                               std::optional<InodeId> row);
  // The names the cache has in `dir`, at `path`, that `names`, all that are
  // there, lack.
  absl::Status CompareNamesGone(InodeId dir, const std::string &path,
                                std::span<const ListedName> names);
  absl::Status CompareObject(InodeId id, const std::string &path,
                             const FileDescriptor &fd, const struct statx &stx);
  absl::Status CompareXattrs(InodeId id, const std::string &path,
                             const FileDescriptor &fd, bool keeps_attributes);
  absl::Status CountNamelessRows();

  // Whether the next start keeps what the cache has of `id` (RecoverDirty):
  // its attributes; and all else, its names in any directory too. An access
  // time's or a store's dirty row takes the attributes alone.
  absl::StatusOr<bool> KeepsAttributes(InodeId id);
  absl::StatusOr<bool> KeepsTheRest(InodeId id);
  // Whether dcfs serves the names that the cache has in directory `dir`: only
  // where it is known to be outside every mountpoint name, too.
  absl::StatusOr<bool> ServesNamesIn(InodeId dir);
  // Puts `id` in `seen_`; whether it was not there.
  bool SeeFirst(InodeId id);
  void Differs(std::string_view path, std::string_view how);
  void Unread(std::string_view path, const absl::Status &why);
  // `read`, a read of the cache for `path`: one that fails on what the cache
  // holds is a difference, and nothing more of `path` is compared.
  absl::Status OrDiffers(std::string_view path, const absl::Status &read);

  Context &ctx_;
  const FileDescriptor &source_;
  NextStart next_;
  absl::FunctionRef<void(std::string_view)> say_;
  SourceComparison found_;
  std::vector<DirectoryToRead> unread_directories_;
  // By the row's id: the objects that a name led to, each compared once.
  absl::flat_hash_set<InodeId> seen_;
};

void Comparison::Differs(std::string_view path, std::string_view how) {
  ++found_.differences;
  say_(absl::StrCat(EscapeBytes(path), ": ", how));
}

void Comparison::Unread(std::string_view path, const absl::Status &why) {
  ++found_.unread;
  say_(absl::StrCat(EscapeBytes(path),
                    ": could not be read: ", StatusToString(why)));
}

absl::Status Comparison::OrDiffers(std::string_view path,
                                   const absl::Status &read) {
  if (read.ok() || !SaysDamage(read)) return read;
  Differs(path, absl::StrCat("the cache has what dcfs never writes: ",
                             StatusToString(read)));
  return absl::OkStatus();
}

bool Comparison::SeeFirst(InodeId id) {
  if (!seen_.insert(id).second) return false;
  ++found_.objects;
  return true;
}

absl::StatusOr<bool> Comparison::KeepsAttributes(InodeId id) {
  if (next_.forgotten.contains(id)) return false;
  if (next_.trusts_dirty_rows) return true;
  ASSIGN_OR_RETURN(bool dirty, IsDirty(ctx_, id));
  return !dirty;
}

absl::StatusOr<bool> Comparison::KeepsTheRest(InodeId id) {
  if (next_.trusts_dirty_rows) return true;
  ASSIGN_OR_RETURN(bool changed, HasMutationMark(ctx_, id));
  return !changed;
}

absl::StatusOr<bool> Comparison::ServesNamesIn(InodeId dir) {
  if (next_.forgotten.contains(dir)) return false;
  // A subvolume's name is recorded below a mountpoint name too
  // (RecordResolved), for its stub.
  ASSIGN_OR_RETURN(bool outside, KnownOutside(ctx_, dir));
  if (!outside) return false;
  return KeepsTheRest(dir);
}

absl::StatusOr<SourceComparison> Comparison::Run(const FileHandle &root,
                                                 const std::string &path) {
  SeeFirst(kRootInode);
  ASSIGN_OR_RETURN(struct statx stx, StatFd(source_));
  RETURN_IF_ERROR(
      OrDiffers(path, CompareObject(kRootInode, path, source_, stx)));
  unread_directories_.push_back(
      {.handle = root, .path = path, .row = kRootInode});
  // The last found first: what is still to be read stays little.
  while (!unread_directories_.empty()) {
    DirectoryToRead dir = std::move(unread_directories_.back());
    unread_directories_.pop_back();
    RETURN_IF_ERROR(ReadDirectory(std::move(dir)));
  }
  RETURN_IF_ERROR(CountNamelessRows());
  return found_;
}

absl::Status Comparison::ReadDirectory(DirectoryToRead dir) {
  absl::StatusOr<FileDescriptor> fd =
      dir.handle.OpenOn(source_, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (!fd.ok()) {
    Unread(dir.path, fd.status());
    return absl::OkStatus();
  }
  absl::StatusOr<struct statx> stx = StatFd(*fd);
  absl::StatusOr<std::vector<ListedName>> names = ReadNames(*fd);
  if (!stx.ok() || !names.ok()) {
    Unread(dir.path, stx.ok() ? names.status() : stx.status());
    return absl::OkStatus();
  }
  if (dir.row.has_value()) {
    ASSIGN_OR_RETURN(bool serves_names, ServesNamesIn(*dir.row));
    if (!serves_names) dir.row = std::nullopt;
  }
  for (const ListedName &listed : *names) {
    RETURN_IF_ERROR(CompareName(dir, *fd, *stx, listed.name));
  }
  if (!dir.row.has_value()) return absl::OkStatus();
  return OrDiffers(dir.path, CompareNamesGone(*dir.row, dir.path, *names));
}

absl::Status Comparison::CompareName(const DirectoryToRead &dir,
                                     const FileDescriptor &fd,
                                     const struct statx &dir_stx,
                                     const std::string &name) {
  std::string path =
      absl::StrCat(dir.path, dir.path.ends_with('/') ? "" : "/", name);
  absl::StatusOr<FileDescriptor> there =
      BackingOpenat(fd, name, O_PATH | O_NOFOLLOW | O_CLOEXEC);
  if (!there.ok()) {
    Unread(path, there.status());
    return absl::OkStatus();
  }
  absl::StatusOr<struct statx> stx =
      BackingStatx(*there, "", AT_EMPTY_PATH, kAttrMask);
  if (!stx.ok()) {
    Unread(path, stx.status());
    return absl::OkStatus();
  }
  return OrDiffers(path,
                   IsBoundary(dir_stx, *stx)
                       ? CompareBoundary(dir, name, path, *there, *stx)
                       : CompareWhatIsThere(dir, name, path, *there, *stx));
}

absl::Status Comparison::CompareBoundary(const DirectoryToRead &dir,
                                         const std::string &name,
                                         const std::string &path,
                                         const FileDescriptor &fd,
                                         const struct statx &stx) {
  if (!dir.row.has_value()) return absl::OkStatus();
  ASSIGN_OR_RETURN(LookupResult cached, CachedLookup(ctx_, *dir.row, name));
  if (cached.kind == LookupResult::Kind::kUnknown) return absl::OkStatus();
  if (cached.kind == LookupResult::Kind::kNegative) {
    DiffersFromAbsent(*dir.row, name, path);
    return absl::OkStatus();
  }
  if (cached.kind == LookupResult::Kind::kFound) {
    ASSIGN_OR_RETURN(bool keeps_name, KeepsTheRest(cached.id));
    if (keeps_name) {
      Differs(path,
              "the cache has an ordinary object where a subvolume begins");
    }
    return absl::OkStatus();
  }
  absl::StatusOr<std::optional<InodeId>> stub =
      StubAt(ctx_.filesystem, fd, stx);
  if (!stub.ok()) {
    Unread(path, stub.status());
    return absl::OkStatus();
  }
  bool same =
      stub->has_value() ? **stub == cached.id : IsPlaceholderStub(cached.id);
  if (!same) Differs(path, "the cache has another subvolume there");
  return absl::OkStatus();
}

void Comparison::DiffersFromAbsent(InodeId dir, const std::string &name,
                                   std::string_view path) {
  if (dir == kRootInode && next_.mountpoints.contains(name)) return;
  Differs(path, "the cache says that there is no such name");
}

absl::Status Comparison::CompareNamedRow(InodeId dir, const std::string &name,
                                         const std::string &path,
                                         std::optional<InodeId> row) {
  ASSIGN_OR_RETURN(LookupResult cached, CachedLookup(ctx_, dir, name));
  if (cached.kind == LookupResult::Kind::kUnknown) return absl::OkStatus();
  if (cached.kind == LookupResult::Kind::kNegative) {
    DiffersFromAbsent(dir, name, path);
    return absl::OkStatus();
  }
  if (cached.kind == LookupResult::Kind::kRefused) {
    Differs(path, "the cache has a subvolume there");
    return absl::OkStatus();
  }
  if (row == cached.id) return absl::OkStatus();
  ASSIGN_OR_RETURN(bool keeps_name, KeepsTheRest(cached.id));
  if (keeps_name) Differs(path, "the cache has another object there");
  return absl::OkStatus();
}

absl::Status Comparison::CompareWhatIsThere(const DirectoryToRead &dir,
                                            const std::string &name,
                                            const std::string &path,
                                            const FileDescriptor &fd,
                                            const struct statx &stx) {
  absl::StatusOr<FileHandle> handle = FileHandle::FromFd(fd);
  absl::StatusOr<uint64_t> generation =
      GenerationOf(ctx_.filesystem, fd, stx.stx_mode);
  if (!handle.ok() || !generation.ok()) {
    Unread(path, handle.ok() ? generation.status() : handle.status());
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(std::optional<InodeId> row,
                   RowOfBackingObject(ctx_, *handle, *generation, stx));
  // Before the comparison, which may end at a damaged row.
  if (S_ISDIR(stx.stx_mode)) {
    unread_directories_.push_back(
        {.handle = *handle, .path = path, .row = row});
  }
  bool compare = row.has_value() && SeeFirst(*row);
  if (dir.row.has_value()) {
    RETURN_IF_ERROR(CompareNamedRow(*dir.row, name, path, row));
  }
  if (!compare) return absl::OkStatus();
  return CompareObject(*row, path, fd, stx);
}

absl::Status Comparison::CompareNamesGone(InodeId dir, const std::string &path,
                                          std::span<const ListedName> names) {
  absl::flat_hash_set<std::string_view> there;
  there.reserve(names.size());
  for (const ListedName &listed : names) there.insert(listed.name);
  return ListDir(
      ctx_, dir, 0,
      [&](std::string_view name, InodeId child,
          int64_t /*next_cursor*/) -> absl::StatusOr<bool> {
        if (there.contains(name)) return true;
        ASSIGN_OR_RETURN(bool keeps_name, KeepsTheRest(child));
        if (keeps_name) {
          Differs(absl::StrCat(path, path.ends_with('/') ? "" : "/", name),
                  "the cache has this name, and the source does not");
        }
        return true;
      });
}

absl::Status Comparison::CompareObject(InodeId id, const std::string &path,
                                       const FileDescriptor &fd,
                                       const struct statx &stx) {
  ASSIGN_OR_RETURN(bool keeps_attributes, KeepsAttributes(id));
  if (!keeps_attributes) ++found_.left_to_the_start;
  ASSIGN_OR_RETURN(bool keeps_the_rest, KeepsTheRest(id));
  if (!keeps_the_rest) return absl::OkStatus();
  ASSIGN_OR_RETURN(CachedAttr cached, GetAttr(ctx_, id));
  if (cached.valid && keeps_attributes) {
    std::string differ = AttributesThatDiffer(cached, stx);
    if (!differ.empty()) Differs(path, absl::StrCat("the cache has ", differ));
  }
  if (S_ISLNK(stx.stx_mode)) {
    absl::StatusOr<std::string> held = CachedReadlink(ctx_, id);
    if (held.ok()) {
      absl::StatusOr<std::string> target = TargetOf(fd, stx.stx_size);
      if (!target.ok()) {
        Unread(path, target.status());
      } else if (*target != *held) {
        Differs(path,
                absl::StrCat("the cache has the target ", EscapeBytes(*held),
                             ", not ", EscapeBytes(*target)));
      }
    } else if (!absl::IsNotFound(held.status())) {
      return held.status();
    }
  }
  if (next_.forgotten.contains(id)) return absl::OkStatus();
  return CompareXattrs(id, path, fd, keeps_attributes);
}

absl::Status Comparison::CompareXattrs(InodeId id, const std::string &path,
                                       const FileDescriptor &fd,
                                       bool keeps_attributes) {
  // A store's dirty row takes this one too (kSqlRecoverForgetStoredXattr).
  auto is_left = [&](std::string_view name) {
    return !keeps_attributes && name == kCapabilityXattr;
  };
  absl::StatusOr<std::vector<std::pair<std::string, std::string>>> read =
      ReadXattrs(ctx_, fd);
  if (!read.ok()) {
    Unread(path, read.status());
    return absl::OkStatus();
  }
  absl::flat_hash_set<std::string> there;
  for (const auto &[name, value] : *read) {
    there.insert(name);
    if (is_left(name)) continue;
    absl::StatusOr<std::optional<std::string>> held = GetXattr(ctx_, id, name);
    if (absl::IsNotFound(held.status())) {
      Differs(path, absl::StrCat("the cache says that there is no xattr ",
                                 EscapeBytes(name)));
      continue;
    }
    RETURN_IF_ERROR(held.status());
    // The values may be secret (a label or a key), so neither is said.
    if (held->has_value() && **held != value) {
      Differs(path, absl::StrCat("the cache has another value of the xattr ",
                                 EscapeBytes(name)));
    }
  }
  // Of a set that is not known whole too, each name that is known is served.
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                   ctx_.db.Prepared(kSqlListPresentXattrs));
  RETURN_IF_ERROR(stmt->Bind(1, id));
  return stmt->ForEachRow([&](sqlite3::Statement &row) {
    std::string name = row.Column<std::string>(0);
    if (!there.contains(name) && !is_left(name)) {
      Differs(path, absl::StrCat("the cache has an xattr ", EscapeBytes(name),
                                 ", and the source does not"));
    }
    return absl::OkStatus();
  });
}

absl::Status Comparison::CountNamelessRows() {
  ASSIGN_OR_RETURN(int64_t rows, CountInodes(ctx_));
  found_.nameless_rows = rows - found_.objects;
  return absl::OkStatus();
}

// Refuses a cache that an earlier mount of still lives.
absl::Status RefuseLiveMounts(sqlite3::Connection &db) {
  ASSIGN_OR_RETURN(std::vector<uint32_t> held, HeldMountsOfThisBoot(db));
  if (held.empty()) return absl::OkStatus();
  ASSIGN_OR_RETURN(FileDescriptor fusectl, MountFusectl());
  std::vector<DeadConnection> live = LookAtHeldMounts(held, fusectl).live;
  if (live.empty()) return absl::OkStatus();
  return FailedPreconditionErrorBuilder() << LiveMountsClause(live);
}

// Whether the next start would carry the dirty rows as they are (StartRun),
// `source` being SOURCE on its own mount.
absl::StatusOr<bool> NextStartTrustsDirtyRows(sqlite3::Connection &db,
                                              const HeldSourceMount &source) {
  ASSIGN_OR_RETURN(bool clean, GetCleanShutdown(db));
  ASSIGN_OR_RETURN(std::optional<std::string> last_boot_id, GetBootId(db));
  ASSIGN_OR_RETURN(std::optional<uint64_t> last_mount_id, GetMountId(db));
  ASSIGN_OR_RETURN(std::string boot_id, ReadBootId());
  ASSIGN_OR_RETURN(uint64_t mount_id, SourceMountId(source));
  return clean && last_boot_id == boot_id && last_mount_id == mount_id;
}

// The names of cache_state.closed_mountpoints, `record` (schema.sql).
absl::StatusOr<absl::btree_set<std::string>> LastMountpoints(
    std::string_view record) {
  absl::ConsumePrefix(&record, ".");
  if (!record.starts_with('/')) {
    return FailedPreconditionErrorBuilder()
           << "the cache is of an earlier dcfs, which did not record what its "
              "mountpoints= were: mount it once first";
  }
  return absl::btree_set<std::string>(
      absl::StrSplit(record, '/', absl::SkipEmpty()));
}

// NextStart::forgotten, `now` being the start's mountpoints=. One that
// does not trust the dirty rows forgets something only if a mutation left one:
// here it always does, which leaves out more than it has to, and never less.
absl::StatusOr<absl::btree_set<InodeId>> ForgottenForMountpoints(
    Context &ctx, const MountpointsOnBacking &now, bool trusts_dirty_rows) {
  ASSIGN_OR_RETURN(std::string record, GetClosedMountpoints(ctx.db));
  ASSIGN_OR_RETURN(absl::btree_set<std::string> either,
                   LastMountpoints(record));
  bool forgets = !trusts_dirty_rows;
  for (const auto &[name, on_backing] : now) {
    // Not a subvolume's: no link crosses one.
    if (on_backing.has_value() && either.insert(name).second) forgets = true;
  }
  if (!forgets || either.empty()) return absl::btree_set<InodeId>();
  ASSIGN_OR_RETURN(std::vector<InodeId> rows, ListNotShownOutside(ctx, either));
  return absl::btree_set<InodeId>(rows.begin(), rows.end());
}

}  // namespace

absl::StatusOr<int64_t> CountInodes(Context &ctx) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, ctx.db.Prepared(kSqlCountInodes));
  std::vector<int64_t> counts;
  RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
    counts.push_back(row.Column<int64_t>(0));
    return absl::OkStatus();
  }));
  return counts.front();  // An aggregate gives one row, always.
}

absl::StatusOr<SourceComparison> CompareWithSource(
    const SourceToCompare &what,
    absl::FunctionRef<void(std::string_view)> say) {
  RETURN_IF_ERROR(RequireFullPrivileges("fsck.dcfs --with-source"));
  ASSIGN_OR_RETURN(sqlite3::Connection db,
                   (sqlite3::ConnectionFactory{.path = what.cache_db,
                                               .flags = SQLITE_OPEN_READONLY}
                        .Open()));
  ASSIGN_OR_RETURN(int64_t version, GetSchemaVersion(db));
  if (version != kSchemaVersion) {
    return FailedPreconditionErrorBuilder()
           << "the cache has schema version " << version << ", not this dcfs's "
           << kSchemaVersion << ": mount it once first";
  }
  RETURN_IF_ERROR(RefuseLiveMounts(db));

  ASSIGN_OR_RETURN(
      FileDescriptor opened,
      BackingOpenat(DirFd::kCwd, what.source, O_RDONLY | O_DIRECTORY));
  ASSIGN_OR_RETURN(FileDescriptor source, CloneSourceNoAtime(opened));
  HeldSourceMount own_mount(std::move(opened));

  MountFds mounts;
  absl::BitGen no_row_is_made{std::seed_seq{0}};
  Context ctx{.db = db, .mounts = mounts, .rng = no_row_is_made};
  ASSIGN_OR_RETURN(RootIdentity root, ProbeRoot(ctx, source));
  if (root.source.kind == SourceIdentity::Kind::kNfs) {
    return UnimplementedErrorBuilder()
           << "the source is on NFS, which dcfs does not serve yet";
  }
  RETURN_IF_ERROR(CheckCacheIsOfSource(db, root, {}).status());
  NextStart next;
  ASSIGN_OR_RETURN(next.trusts_dirty_rows,
                   NextStartTrustsDirtyRows(db, own_mount));
  ASSIGN_OR_RETURN(
      MountpointsOnBacking mountpoints,
      CheckMountpointsOnBacking(ctx.filesystem, source, what.mountpoints));
  for (const auto &[name, on_backing] : mountpoints) {
    next.mountpoints.insert(name);
  }
  ASSIGN_OR_RETURN(
      next.forgotten,
      ForgottenForMountpoints(ctx, mountpoints, next.trusts_dirty_rows));
  return Comparison(ctx, source, std::move(next), say)
      .Run(root.handle, what.source);
}

}  // namespace dcfs
