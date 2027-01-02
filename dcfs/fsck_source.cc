// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/fsck_source.h"

#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/types.h>

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <ctime>
#include <deque>
#include <iterator>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/nullability.h"
#include "absl/base/thread_annotations.h"
#include "absl/container/btree_set.h"
#include "absl/container/fixed_array.h"
#include "absl/container/flat_hash_map.h"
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
#include "bedrock/proc_status.h"
#include "bedrock/span_of.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/backing_filesystem.h"
#include "dcfs/clone_source.h"
#include "dcfs/context.h"
#include "dcfs/device_id.h"
#include "dcfs/disk_wait.h"
#include "dcfs/file_handle.h"
#include "dcfs/held_mounts.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/migrate.h"
#include "dcfs/mount_fds.h"
#include "dcfs/mountpoints.h"
#include "dcfs/mounts_below.h"
#include "dcfs/sql_statements.h"
#include "dcfs/subvolume.h"
#include "dcfs/time_convert.h"
#include "fusewire/proc_dir.h"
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
  mode_t type = 0;  // S_IFMT's bits; 0 if the listing does not say
};
struct Listing {
  // Its ".." is itself: only a filesystem's root is its own parent, and a
  // directory's ".." is not the mount's but the filesystem's.
  // Pinned: CloneFactsTest.OnlyAFilesystemsRootIsItsOwnParent
  // `ino` is the directory's: a filesystem may list numbers that are none, "."
  // and ".." with the same one.
  bool IsOwnParent(uint64_t ino) const { return self == ino && parent == ino; }

  std::vector<ListedName> names;
  // The inode numbers of "." and "..". They differ where a listing has neither.
  uint64_t self = 0;
  uint64_t parent = 1;
};

void AddDirent(const Dirent &dirent, Listing &listing) {
  if (dirent.name == ".") {
    listing.self = dirent.ino;
  } else if (dirent.name == "..") {
    listing.parent = dirent.ino;
  } else {
    listing.names.push_back({.ino = dirent.ino,
                             .name = std::string(dirent.name),
                             .type = ModeOfDirentType(dirent.type)});
  }
}

// A directory that was found and is still to be read.
struct DirectoryToRead {
  FileHandle handle;
  std::string path;
  // Its row, unless the names in it are not compared.
  std::optional<InodeId> row = std::nullopt;
};

// All names of `dir`, in the order of their inode numbers, in which most
// filesystems have the inodes on the disk (RecordParts in backing.cc).
absl::StatusOr<Listing> ReadNames(const FileDescriptor &dir) {
  Listing listing;
  absl::FixedArray<uint64_t> buffer(kDirentBufferBytes / sizeof(uint64_t));
  std::span<uint64_t> room(buffer);
  for (ssize_t got = 1; got > 0;) {
    ASSIGN_OR_RETURN(got,
                     BackingGetdents64(dir, room.data(), room.size_bytes()));
    RETURN_IF_ERROR(ForEveryDirent(
        SpanOf(reinterpret_cast<const char *>(room.data()),
               static_cast<size_t>(got)),
        [&](const Dirent &dirent) { AddDirent(dirent, listing); }));
  }
  absl::c_sort(listing.names, [](const ListedName &a, const ListedName &b) {
    return std::pair(a.ino, std::string_view(a.name)) <
           std::pair(b.ino, std::string_view(b.name));
  });
  return listing;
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

// What to make unknown of `row`.
struct Repair {
  enum class Kind {
    kAttributes,
    // Its attributes and xattrs, and that it is known to be outside every name
    // of mountpoints: its recorded link count is below the object's,
    // which it must never be, attributes known or not (schema.sql). Unknown
    // attributes alone would leave the count.
    kSide,
    kXattrs,
    kName,  // `name` in it, a directory
    // What of it cannot be decoded: its attributes, or all of it if it has
    // lost its generation or its handle, without which it serves nobody.
    kUndecodable,
  };
  Kind kind;
  InodeId row = 0;
  std::string name = {};

  bool operator==(const Repair &) const = default;
};

// The repair of what the cache has at `name` of `dir`.
Repair NameIn(InodeId dir, std::string_view name) {
  return {.kind = Repair::Kind::kName, .row = dir, .name = std::string(name)};
}

// What `status` says, in one line.
std::string_view StatusToString(const absl::Status &status) {
  std::string_view message = status.message();
  return message.substr(0, message.find('\n'));
}

constexpr std::string_view kCacheIsDamaged =
    "the cache has what dcfs never writes";

// How the damage that `status` says is a difference.
std::string WhatIsDamaged(const absl::Status &status) {
  return absl::StrCat(kCacheIsDamaged, ": ", StatusToString(status));
}

// How many repairs of a cache of `rows` rows are made. A forgotten name costs a
// read of its whole directory, with the attributes of all that is in it, which
// is ten objects or more in most; so with a tenth of the rows wrong about as
// much is read again as after a deletion of the cache, whose next start owes
// nothing to a cache that is so wrong. A small cache is repaired whatever is
// wrong with it: neither costs much, and only a repair keeps the file handles.
int64_t MostRepairs(int64_t rows) {
  constexpr int64_t kRowsForEach = 10;
  constexpr int64_t kAlwaysRepaired = 1000;
  return std::max(kAlwaysRepaired, rows / kRowsForEach);
}

std::string RowName(InodeId id) {
  return absl::StrCat("the object of row ", id);
}

// The handle of the row `id`. Each has one, so one without is damaged.
absl::StatusOr<FileHandle> HandleOfRow(Context &ctx, InodeId id) {
  absl::StatusOr<FileHandle> handle = GetHandle(ctx, id);
  if (!absl::IsNotFound(handle.status())) return handle;
  return InvalidArgumentErrorBuilder() << "it has no handle";
}

// Whether all of the row `id` can be decoded.
absl::Status DecodeRow(Context &ctx, InodeId id) {
  RETURN_IF_ERROR(GetAttr(ctx, id).status());
  return HandleOfRow(ctx, id).status();
}

// What the next start does with the cache before it serves it.
struct NextStart {
  // It carries the dirty rows as they are (StartRun).
  bool trusts_dirty_rows = false;
  // If not, it carries those that the last run carried and did not mark again.
  bool keeps_carried_rows = false;
  // mountpoints=. It makes one that the cache has as absent unknown
  // (NoteMountpoints).
  absl::btree_set<std::string> mountpoints;
  // These, and the last start's, without the subvolumes, which no link crosses:
  // what is not shown to be outside them is not kept (ForgetForMountpoints).
  absl::btree_set<std::string> guarded;
  // The rows of which it forgets all that can change, because of these names
  // (ForgetForMountpoints).
  absl::btree_set<InodeId> forgotten;
  // It forgets every row's attributes and the value of every xattr, as SOURCE's
  // mount may show them otherwise than at the last start
  // (ForgetOwnersMappedOtherwise).
  bool forgets_owners = false;
};

class Comparison {
 public:
  Comparison(Context &ctx, const FileDescriptor &source, NextStart next,
             absl::FunctionRef<void(std::string_view)> say)
      : ctx_(ctx), source_(source), next_(std::move(next)), say_(say) {}

  // Compares the tree whose root `root` is, at `path`.
  absl::StatusOr<SourceComparison> Run(const FileHandle &root,
                                       const std::string &path)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // What Run found that can be made unknown.
  const std::deque<Repair> &repairs() const { return repairs_; }
  // The rows that Run found can be deleted: their objects are gone.
  const std::vector<InodeId> &gone() const { return gone_; }

 private:
  // Failures of the cache are returned, of the source are said and counted
  // (Unread): what they hide may be all that is wrong with it.
  absl::Status ReadDirectory(DirectoryToRead dir)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // Why no row may be deleted for its object having no name, as
  // SourceComparison::rows_stay. An error if the source does not say.
  absl::StatusOr<std::string> WhyRowsStay() const;
  // Asks the handle of each row that no name led to.
  absl::Status FindGoneRows();
  // The rows that cannot be decoded, which the damage met on the walk is from.
  absl::Status FindUndecodableRows();
  absl::Status CompareName(const DirectoryToRead &dir, const FileDescriptor &fd,
                           const struct statx &dir_stx, const std::string &name)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status CompareWhatIsThere(const DirectoryToRead &dir,
                                  const std::string &name,
                                  const std::string &path,
                                  const FileDescriptor &fd,
                                  const struct statx &stx)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  // `names_kept`: false for a directory that WhyNamesCannotBeKept names.
  absl::Status CompareBoundary(const DirectoryToRead &dir,
                               const std::string &name, const std::string &path,
                               const FileDescriptor &fd,
                               const struct statx &stx, bool names_kept);
  // The cache has `name` of `dir`, at `path`, as absent, and it is there.
  void DiffersFromAbsent(InodeId dir, const std::string &name,
                         std::string_view path);
  // What the cache has at `name` of `dir`, where the object of `row` is.
  absl::Status CompareNamedRow(InodeId dir, const std::string &name,
                               const std::string &path,
                               std::optional<InodeId> row);
  // The names the cache has in `dir`, at `path`, that `names`, all that are
  // there, lack; and what it says of each that it knows from a listing alone.
  absl::Status CompareListing(InodeId dir, const std::string &path,
                              std::span<const ListedName> names);
  absl::Status CompareObject(InodeId id, const std::string &path,
                             const FileDescriptor &fd, const struct statx &stx)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);
  absl::Status CompareTarget(InodeId id, const std::string &path,
                             const FileDescriptor &fd, const struct statx &stx);
  absl::Status CompareXattrs(InodeId id, const std::string &path,
                             const FileDescriptor &fd, bool keeps_attributes)
      ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk);

  // Whether the next start keeps what the cache has of `id` (RecoverDirty), but
  // for owners that are mapped otherwise (NextStart::forgets_owners):
  // its attributes; and all else, its names in any directory too. An access
  // time's or a store's dirty row takes the attributes alone.
  absl::StatusOr<bool> KeepsAttributes(InodeId id);
  absl::StatusOr<bool> KeepsTheRest(InodeId id);
  // Whether the next start leaves the dirty row of `id`, if any, as it is.
  absl::StatusOr<bool> KeepsDirtyRow(InodeId id);
  // Whether dcfs serves the names that the cache has in directory `dir`: only
  // where it is known to be outside every mountpoint name, too.
  absl::StatusOr<bool> ServesNamesIn(InodeId dir);
  // Puts `id` in `seen_`; whether it was not there.
  bool SeeFirst(InodeId id);
  // `repair` cures the difference, if anything short of a new cache does.
  void Differs(std::string_view path, std::string_view how,
               std::optional<Repair> repair = std::nullopt);
  void Note(Repair repair);
  void Unread(std::string_view path, const absl::Status &why);
  // `read`, a read of the cache for `path`: one that fails on what the cache
  // holds is a difference, and nothing more of `path` is compared.
  absl::Status OrDiffers(std::string_view path, const absl::Status &read);

  Context &ctx_;
  Request request_;  // The comparison's own: no request asks for it.
  const FileDescriptor &source_;
  NextStart next_;
  absl::FunctionRef<void(std::string_view)> say_;
  SourceComparison found_;
  std::vector<DirectoryToRead> unread_directories_;
  // By the row's id: the objects that a name led to, each compared once.
  absl::flat_hash_set<InodeId> seen_;
  // Empty once there would be more than `most_repairs_`.
  std::deque<Repair> repairs_;
  std::vector<InodeId> gone_;
  // The source is a whole filesystem, or a btrfs subvolume, which no link
  // crosses either.
  bool is_whole_ = false;
  // The differences that are what the cache cannot say (OrDiffers), which was
  // passed over.
  int64_t damaged_ = 0;
  int64_t most_repairs_ = 0;
};

void Comparison::Differs(std::string_view path, std::string_view how,
                         std::optional<Repair> repair) {
  ++found_.differences;
  say_(absl::StrCat(EscapeBytes(path), ": ", how));
  if (repair.has_value()) Note(*std::move(repair));
}

void Comparison::Note(Repair repair) {
  if (found_.too_many_to_repair) return;
  ++found_.repairable;
  // Each xattr that differs says the same.
  if (!repairs_.empty() && repairs_.back() == repair) return;
  repairs_.push_back(std::move(repair));
  if (std::cmp_greater(repairs_.size(), most_repairs_)) {
    found_.too_many_to_repair = true;
    repairs_.clear();
    found_.repairable = 0;
  }
}

void Comparison::Unread(std::string_view path, const absl::Status &why) {
  ++found_.unread;
  say_(absl::StrCat(EscapeBytes(path),
                    ": could not be read: ", StatusToString(why)));
}

absl::Status Comparison::OrDiffers(std::string_view path,
                                   const absl::Status &read) {
  if (read.ok() || !SaysDamage(read)) return read;
  ++damaged_;
  Differs(path, WhatIsDamaged(read));
  return absl::OkStatus();
}

bool Comparison::SeeFirst(InodeId id) {
  if (!seen_.insert(id).second) return false;
  ++found_.objects;
  return true;
}

absl::StatusOr<bool> Comparison::KeepsAttributes(InodeId id) {
  if (next_.forgotten.contains(id)) return false;
  ASSIGN_OR_RETURN(bool keeps, KeepsDirtyRow(id));
  if (keeps) return true;
  ASSIGN_OR_RETURN(bool dirty, IsDirty(ctx_, id));
  return !dirty;
}

absl::StatusOr<bool> Comparison::KeepsDirtyRow(InodeId id) {
  if (next_.trusts_dirty_rows) return true;
  if (!next_.keeps_carried_rows) return false;
  return IsCarried(ctx_, id);
}

absl::StatusOr<bool> Comparison::KeepsTheRest(InodeId id) {
  ASSIGN_OR_RETURN(bool keeps, KeepsDirtyRow(id));
  if (keeps) return true;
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
  ASSIGN_OR_RETURN(int64_t rows, CountInodes(ctx_));
  most_repairs_ = MostRepairs(rows);
  SeeFirst(kRootInode);
  ASSIGN_OR_RETURN(struct statx stx, StatFd(ctx_, request_, source_));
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
  found_.nameless_rows = rows - found_.objects;
  if (found_.nameless_rows != 0) {
    absl::StatusOr<std::string> why = WhyRowsStay();
    if (!why.ok()) Unread(path, why.status());
    found_.rows_stay =
        why.ok() ? *std::move(why) : "the source could not be asked";
    if (found_.rows_stay.empty()) RETURN_IF_ERROR(FindGoneRows());
  }
  if (damaged_ != 0) RETURN_IF_ERROR(FindUndecodableRows());
  return found_;
}

absl::StatusOr<std::string> Comparison::WhyRowsStay() const {
  if (found_.unread != 0) return "a part of the source could not be read";
  if (damaged_ != 0) return std::string(kCacheIsDamaged);
  if (found_.too_many_to_repair) return "too much differs for a repair";
  if (!is_whole_) {
    return "the source is only a directory in its filesystem, and may have "
           "a link outside";
  }
  ASSIGN_OR_RETURN(struct statvfs vfs, BackingFstatvfs(source_));
  if ((vfs.f_flag & ST_RDONLY) != 0) {
    return "the source is read-only, so a sync would not show that what is "
           "gone stays gone";
  }
  return "";
}

absl::Status Comparison::FindGoneRows() {
  RETURN_IF_ERROR(ListInodes(ctx_, [&](InodeId id) -> absl::Status {
    if (seen_.contains(id)) return absl::OkStatus();
    absl::StatusOr<FileHandle> handle = HandleOfRow(ctx_, id);
    if (!handle.ok()) return OrDiffers(RowName(id), handle.status());
    absl::Status opened = handle->OpenOn(source_, O_PATH | O_CLOEXEC).status();
    if (CarriedErrno(opened) == ESTALE) {
      gone_.push_back(id);
    } else if (!opened.ok()) {
      Unread(RowName(id), opened);
    }
    return absl::OkStatus();
  }));
  if (damaged_ != 0) {
    gone_.clear();
    found_.rows_stay = kCacheIsDamaged;
  }
  found_.gone_rows = std::ssize(gone_);
  return absl::OkStatus();
}

absl::Status Comparison::FindUndecodableRows() {
  std::vector<InodeId> rows;
  RETURN_IF_ERROR(ListInodes(ctx_, [&](InodeId id) -> absl::Status {
    absl::Status decoded = DecodeRow(ctx_, id);
    if (decoded.ok() || !SaysDamage(decoded)) return decoded;
    say_(absl::StrCat("row ", id,
                      " cannot be decoded: ", StatusToString(decoded)));
    rows.push_back(id);
    return absl::OkStatus();
  }));
  if (rows.empty()) return absl::OkStatus();
  for (InodeId id : rows) {
    Note({.kind = Repair::Kind::kUndecodable, .row = id});
  }
  // They cure each difference they made, which may be more or fewer.
  if (!found_.too_many_to_repair) {
    found_.repairable += damaged_ - std::ssize(rows);
  }
  return absl::OkStatus();
}

absl::Status Comparison::ReadDirectory(DirectoryToRead dir) {
  absl::StatusOr<FileDescriptor> fd =
      dir.handle.OpenOn(source_, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (!fd.ok()) {
    Unread(dir.path, fd.status());
    return absl::OkStatus();
  }
  absl::StatusOr<struct statx> stx = StatFd(ctx_, request_, *fd);
  absl::StatusOr<Listing> listing = ReadNames(*fd);
  if (!stx.ok() || !listing.ok()) {
    Unread(dir.path, stx.ok() ? listing.status() : stx.status());
    return absl::OkStatus();
  }
  if (dir.row == kRootInode) {
    is_whole_ = listing->IsOwnParent(stx->stx_ino) ||
                ctx_.filesystem.subvolume_root_ino == stx->stx_ino;
  }
  if (dir.row.has_value()) {
    ASSIGN_OR_RETURN(bool serves_names, ServesNamesIn(*dir.row));
    if (!serves_names) dir.row = std::nullopt;
  }
  for (const ListedName &listed : listing->names) {
    RETURN_IF_ERROR(CompareName(dir, *fd, *stx, listed.name));
  }
  if (!dir.row.has_value()) return absl::OkStatus();
  return OrDiffers(dir.path,
                   CompareListing(*dir.row, dir.path, listing->names));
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
  absl::StatusOr<std::optional<std::string_view>> names_not_kept =
      WhyNamesCannotBeKept(ctx_.filesystem, *there, *stx);
  if (!names_not_kept.ok()) {
    Unread(path, names_not_kept.status());
    return absl::OkStatus();
  }
  bool names_kept = !names_not_kept->has_value();
  return OrDiffers(
      path, IsBoundary(dir_stx, *stx) || !names_kept
                ? CompareBoundary(dir, name, path, *there, *stx, names_kept)
                : CompareWhatIsThere(dir, name, path, *there, *stx));
}

absl::Status Comparison::CompareBoundary(const DirectoryToRead &dir,
                                         const std::string &name,
                                         const std::string &path,
                                         const FileDescriptor &fd,
                                         const struct statx &stx,
                                         bool names_kept) {
  if (!dir.row.has_value()) return absl::OkStatus();
  ASSIGN_OR_RETURN(LookupResult cached, CachedLookup(ctx_, *dir.row, name));
  if (cached.kind == LookupResult::Kind::kUnknown) return absl::OkStatus();
  if (cached.kind == LookupResult::Kind::kNegative) {
    DiffersFromAbsent(*dir.row, name, path);
    return absl::OkStatus();
  }
  if (cached.kind == LookupResult::Kind::kRefused) {
    absl::Status decoded = GetSubvolume(ctx_, cached.id).status();
    if (!decoded.ok() && SaysDamage(decoded)) {
      Differs(path, WhatIsDamaged(decoded), NameIn(*dir.row, name));
      return absl::OkStatus();
    }
    RETURN_IF_ERROR(decoded);
  }
  if (cached.kind == LookupResult::Kind::kFound) {
    ASSIGN_OR_RETURN(bool keeps_name, KeepsTheRest(cached.id));
    if (keeps_name) {
      Differs(path, "the cache has an ordinary object where a subvolume begins",
              NameIn(*dir.row, name));
    }
    return absl::OkStatus();
  }
  // A directory whose names cannot be kept has no identity of its own either.
  absl::StatusOr<std::optional<InodeId>> stub = std::nullopt;
  if (names_kept) stub = StubAt(ctx_.filesystem, fd, stx);
  if (!stub.ok()) {
    Unread(path, stub.status());
    return absl::OkStatus();
  }
  bool same =
      stub->has_value() ? **stub == cached.id : IsPlaceholderStub(cached.id);
  if (!same) {
    Differs(path, "the cache has another subvolume there",
            NameIn(*dir.row, name));
  }
  return absl::OkStatus();
}

void Comparison::DiffersFromAbsent(InodeId dir, const std::string &name,
                                   std::string_view path) {
  if (dir == kRootInode && next_.mountpoints.contains(name)) return;
  Differs(path, "the cache says that there is no such name", NameIn(dir, name));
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
    Differs(path, "the cache has a subvolume there", NameIn(dir, name));
    return absl::OkStatus();
  }
  if (row == cached.id) return absl::OkStatus();
  ASSIGN_OR_RETURN(bool keeps_name, KeepsTheRest(cached.id));
  if (keeps_name) {
    Differs(path, "the cache has another object there", NameIn(dir, name));
  }
  return absl::OkStatus();
}

absl::Status Comparison::CompareWhatIsThere(const DirectoryToRead &dir,
                                            const std::string &name,
                                            const std::string &path,
                                            const FileDescriptor &fd,
                                            const struct statx &stx) {
  absl::StatusOr<FileHandle> handle = FileHandle::FromFd(fd);
  absl::StatusOr<uint64_t> generation =
      handle.ok() ? GenerationOf(ctx_.filesystem, *handle, fd, stx.stx_mode)
                  : handle.status();
  if (!generation.ok()) {
    Unread(path, generation.status());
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

absl::Status Comparison::CompareListing(InodeId dir, const std::string &path,
                                        std::span<const ListedName> names) {
  absl::flat_hash_map<std::string_view, const ListedName *absl_nonnull> there;
  there.reserve(names.size());
  for (const ListedName &name : names) there.emplace(name.name, &name);
  return ListEntries(
      ctx_, dir, 0, ListingOf::kNames,
      [&](std::string_view name, InodeId child, int64_t /*next_cursor*/,
          const CachedAttr *absl_nullable /*attr*/,
          const ListedAs *absl_nullable listed) -> absl::StatusOr<bool> {
        auto found = there.find(name);
        std::string_view how;
        if (found == there.end()) {
          how = "the cache has this name, and the source does not";
        } else if (listed != nullptr && (listed->ino != found->second->ino ||
                                         listed->type != found->second->type)) {
          how = "the cache lists another object there";
        } else {
          return true;
        }
        // (A listed name has no row of its own that the start may forget.)
        ASSIGN_OR_RETURN(bool keeps_name, KeepsTheRest(child));
        if (keeps_name) {
          Differs(absl::StrCat(path, path.ends_with('/') ? "" : "/", name), how,
                  NameIn(dir, name));
        }
        return true;
      });
}

absl::Status Comparison::CompareObject(InodeId id, const std::string &path,
                                       const FileDescriptor &fd,
                                       const struct statx &stx) {
  ASSIGN_OR_RETURN(bool keeps_attributes, KeepsAttributes(id));
  bool compares_attributes = keeps_attributes && !next_.forgets_owners;
  if (!compares_attributes) ++found_.left_to_the_start;
  ASSIGN_OR_RETURN(bool keeps_the_rest, KeepsTheRest(id));
  if (!keeps_the_rest) return absl::OkStatus();
  ASSIGN_OR_RETURN(CachedAttr cached, GetAttr(ctx_, id));
  // A directory's count is none of its names.
  bool count_too_low =
      !S_ISDIR(stx.stx_mode) && cached.st.st_nlink < stx.stx_nlink;
  if (cached.valid && compares_attributes) {
    std::string differ = AttributesThatDiffer(cached, stx);
    if (!differ.empty()) {
      Differs(path, absl::StrCat("the cache has ", differ),
              Repair{.kind = count_too_low ? Repair::Kind::kSide
                                           : Repair::Kind::kAttributes,
                     .row = id});
    }
  } else if (count_too_low && !next_.forgotten.contains(id)) {
    // Unknown attributes leave it (schema.sql, inodes.nlink), and with it that
    // the object is known to be outside every name of mountpoints=, which the
    // next record of them then does not judge again (RecordAttrs).
    Differs(path,
            absl::StrCat("the cache has link count ", cached.st.st_nlink,
                         ", not ", stx.stx_nlink),
            Repair{.kind = Repair::Kind::kSide, .row = id});
  }
  if (S_ISLNK(stx.stx_mode)) RETURN_IF_ERROR(CompareTarget(id, path, fd, stx));
  if (next_.forgotten.contains(id)) return absl::OkStatus();
  return CompareXattrs(id, path, fd, keeps_attributes);
}

absl::Status Comparison::CompareTarget(InodeId id, const std::string &path,
                                       const FileDescriptor &fd,
                                       const struct statx &stx) {
  absl::StatusOr<CachedTarget> held = CachedReadlink(ctx_, id);
  if (absl::IsNotFound(held.status())) return absl::OkStatus();
  RETURN_IF_ERROR(held.status());
  absl::StatusOr<std::string> target = TargetOf(fd, stx.stx_size);
  if (!target.ok()) {
    Unread(path, target.status());
  } else if (*target != held->target) {
    Differs(path,
            absl::StrCat("the cache has the target ", EscapeBytes(held->target),
                         ", not ", EscapeBytes(*target)));
  }
  return absl::OkStatus();
}

absl::Status Comparison::CompareXattrs(InodeId id, const std::string &path,
                                       const FileDescriptor &fd,
                                       bool keeps_attributes) {
  // A store's dirty row takes this one too (kSqlRecoverForgetStoredXattr).
  auto is_left = [&](std::string_view name) {
    return !keeps_attributes && name == kCapabilityXattr;
  };
  absl::StatusOr<std::vector<std::pair<std::string, std::string>>> read =
      ReadXattrs(ctx_, request_, fd);
  if (!read.ok()) {
    Unread(path, read.status());
    return absl::OkStatus();
  }
  Repair forget = {.kind = Repair::Kind::kXattrs, .row = id};
  absl::flat_hash_set<std::string> there;
  for (const auto &[name, value] : *read) {
    there.insert(name);
    if (is_left(name)) continue;
    absl::StatusOr<std::optional<std::string>> held = GetXattr(ctx_, id, name);
    if (absl::IsNotFound(held.status())) {
      Differs(path,
              absl::StrCat("the cache says that there is no xattr ",
                           EscapeBytes(name)),
              forget);
      continue;
    }
    RETURN_IF_ERROR(held.status());
    // The values may be secret (a label or a key), so neither is said.
    if (held->has_value() && **held != value && !next_.forgets_owners) {
      Differs(path,
              absl::StrCat("the cache has another value of the xattr ",
                           EscapeBytes(name)),
              forget);
    }
  }
  if (next_.forgets_owners) return absl::OkStatus();
  // Of a set that is not known whole too, each name that is known is served.
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                   ctx_.db.Prepared(kSqlListPresentXattrs));
  RETURN_IF_ERROR(stmt->Bind(1, id));
  return stmt->ForEachRow([&](sqlite3::Statement &row) {
    std::string name = row.Column<std::string>(0);
    if (!there.contains(name) && !is_left(name)) {
      Differs(path,
              absl::StrCat("the cache has an xattr ", EscapeBytes(name),
                           ", and the source does not"),
              forget);
    }
    return absl::OkStatus();
  });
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

// Sets which dirty rows the next start carries as they are (StartRun), `source`
// being SOURCE on its own mount.
absl::Status SetWhatIsCarried(sqlite3::Connection &db,
                              const HeldSourceMount &source, NextStart &next) {
  ASSIGN_OR_RETURN(bool clean, GetCleanShutdown(db));
  ASSIGN_OR_RETURN(std::optional<std::string> last_boot_id, GetBootId(db));
  ASSIGN_OR_RETURN(std::optional<uint64_t> last_mount_id, GetMountId(db));
  ASSIGN_OR_RETURN(std::string boot_id, ReadBootId());
  ASSIGN_OR_RETURN(uint64_t mount_id, SourceMountId(source));
  next.keeps_carried_rows =
      last_boot_id == boot_id && last_mount_id == mount_id;
  next.trusts_dirty_rows = clean && next.keeps_carried_rows;
  return absl::OkStatus();
}

// Sets whether the next start forgets the owners, by the record and the
// condition of its ForgetOwnersMappedOtherwise. What a mount's mapping is that
// the kernel does not show is known only of the mount that the last start had.
absl::Status SetWhetherOwnersAreForgotten(sqlite3::Connection &db,
                                          const SourceIdMap &id_map,
                                          NextStart &next) {
  OverflowIds shown;
  // As a start, which needs them of no other SOURCE.
  if (!id_map.empty()) {
    ASSIGN_OR_RETURN(ProcDir proc, ProcDir::Open());
    ASSIGN_OR_RETURN(shown, proc.ReadOverflowIds());
  }
  ASSIGN_OR_RETURN(std::optional<std::string> last, GetSourceIdMap(db));
  bool is_known = id_map != kIdMapNotShown || next.keeps_carried_rows;
  next.forgets_owners = last != IdMapRecord(id_map, shown) || !is_known;
  return absl::OkStatus();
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

// Sets what the next start forgets for the names of mountpoints=, `now`
// being its own. One that does not trust the dirty rows forgets something only
// if a mutation left one: here it always does, which leaves out more than it
// has to, and never less.
absl::Status SetWhatIsForgotten(Context &ctx, const MountpointsOnBacking &now,
                                NextStart &next) {
  ASSIGN_OR_RETURN(std::string record, GetClosedMountpoints(ctx.db));
  ASSIGN_OR_RETURN(next.guarded, LastMountpoints(record));
  bool forgets = !next.trusts_dirty_rows;
  for (const auto &[name, on_backing] : now) {
    next.mountpoints.insert(name);
    // Not a subvolume's: no link crosses one.
    if (on_backing.has_value() && next.guarded.insert(name).second) {
      forgets = true;
    }
  }
  if (!forgets || next.guarded.empty()) return absl::OkStatus();
  ASSIGN_OR_RETURN(std::vector<InodeId> rows,
                   ListNotShownOutside(ctx, next.guarded));
  next.forgotten.insert(rows.begin(), rows.end());
  return absl::OkStatus();
}

// A row whose id, generation and handle are sound stays, for the file handles
// of NFS clients. Its attributes are read again, and its names if it is a
// directory's.
absl::Status ForgetUndecodable(Context &ctx, InodeId id) {
  RETURN_IF_ERROR(ForgetValues(ctx, id));
  InodeId ids[] = {id};
  RETURN_IF_ERROR(ForgetSides(ctx, ids));
  absl::Status decoded = DecodeRow(ctx, id);
  if (decoded.ok() || !SaysDamage(decoded)) return decoded;
  // Not the root's: a cache in which its generation or its handle is bad is
  // refused before anything is compared (CheckCacheIsOfSource).
  return DeleteInode(ctx, id);
}

absl::Status Forget(Context &ctx, const Repair &repair) {
  switch (repair.kind) {
    case Repair::Kind::kAttributes:
      return MarkAttrsUnknown(ctx, repair.row);
    case Repair::Kind::kSide:
      return ForgetSide(ctx, repair.row);
    case Repair::Kind::kXattrs:
      return MarkXattrsUnknown(ctx, repair.row);
    case Repair::Kind::kName:
      return ForgetName(ctx, repair.row, repair.name);
    case Repair::Kind::kUndecodable:
      return ForgetUndecodable(ctx, repair.row);
  }
}

// Makes durable what was changed of the source: what is gone does not come back
// with a power loss. The syncfs of a filesystem that has stopped may succeed
// and do nothing (SyncfsMadeDurable in backing.cc); what follows it fails then.
absl::Status MakeDurable(const BackingFilesystem &filesystem,
                         const FileDescriptor &source) {
  RETURN_IF_ERROR(BackingSyncfs(source));
  if (filesystem.sync_scheme == SyncScheme::kOneCommit) {
    return StartFilesystemCommit(source).status();
  }
  return BackingFsync(source);
}

// Makes all of `repairs` unknown and deletes the rows `gone`, or nothing. What
// lost its name behind dcfs may be below one of `guarded` now, with all that is
// in it, though its row says that it is known to be outside and nothing else of
// it differs. So a forgotten name has the cache doubt that of all that its
// names do not show to be so, as a start with another name does. A deleted row
// takes names along too.
absl::Status MakeUnknown(sqlite3::Connection &db,
                         const std::deque<Repair> &repairs,
                         std::span<const InodeId> gone,
                         const absl::btree_set<std::string> &guarded) {
  MountFds mounts;
  absl::BitGen no_row_is_made{std::seed_seq{0}};
  Context ctx{.db = db, .mounts = mounts, .rng = no_row_is_made};
  bool forgets_a_name =
      !gone.empty() || absl::c_any_of(repairs, [](const Repair &repair) {
        return repair.kind == Repair::Kind::kName ||
               repair.kind == Repair::Kind::kUndecodable;
      });
  return db.Transaction(
      [&]() -> absl::Status {
        for (const Repair &repair : repairs) {
          RETURN_IF_ERROR(Forget(ctx, repair));
        }
        for (InodeId id : gone) RETURN_IF_ERROR(DeleteInode(ctx, id));
        if (!forgets_a_name || guarded.empty()) return absl::OkStatus();
        ASSIGN_OR_RETURN(std::vector<InodeId> rows,
                         ListNotShownOutside(ctx, guarded));
        return ForgetSides(ctx, rows);
      },
      sqlite3::Durability::kSync);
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

absl::Status ListInodes(Context &ctx,
                        absl::FunctionRef<absl::Status(InodeId)> visit) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, ctx.db.Prepared(kSqlListInodes));
  return stmt->ForEachRow(
      [&](sqlite3::Statement &row) { return visit(row.Column<InodeId>(0)); });
}

absl::Status ForgetValues(Context &ctx, InodeId id) {
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt,
                   ctx.db.Prepared(kSqlForgetValues));
  RETURN_IF_ERROR(stmt->Bind(1, id));
  return stmt->ExecuteOnce();
}

absl::StatusOr<SourceComparison> CompareWithSource(
    const SourceToCompare &what,
    absl::FunctionRef<void(std::string_view)> say) {
  RETURN_IF_ERROR(RequireFullPrivileges("fsck.dcfs --with-source"));
  // The caller has looked for a rollback journal (CheckCacheDatabase).
  sqlite3::ConnectionFactory look = {
      .path = what.cache_db, .flags = SQLITE_OPEN_READWRITE, .only_look = true};
  ASSIGN_OR_RETURN(sqlite3::Connection db, look.Open());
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
  ASSIGN_OR_RETURN(SourceClones clones, CloneSourceToServe(opened));
  FileDescriptor source = std::move(clones.no_atime);
  HeldSourceMount own_mount(std::move(opened));

  MountFds mounts;
  absl::BitGen no_row_is_made{std::seed_seq{0}};
  Context ctx{.db = db, .mounts = mounts, .rng = no_row_is_made};
  Request request;  // Of this look at the root: no request asks for it.
  ASSIGN_OR_RETURN(RootIdentity root, ProbeRoot(ctx, request, source));
  if (root.source.kind == SourceIdentity::Kind::kNfs) {
    return UnimplementedErrorBuilder()
           << "the source is on NFS, which dcfs does not serve yet";
  }
  RETURN_IF_ERROR(CheckCacheIsOfSource(db, root, {}).status());
  NextStart next;
  RETURN_IF_ERROR(SetWhatIsCarried(db, own_mount, next));
  RETURN_IF_ERROR(SetWhetherOwnersAreForgotten(db, clones.id_map, next));
  ASSIGN_OR_RETURN(
      MountpointsOnBacking mountpoints,
      CheckMountpointsOnBacking(ctx.filesystem, source, what.mountpoints));
  RETURN_IF_ERROR(SetWhatIsForgotten(ctx, mountpoints, next));
  absl::btree_set<std::string> guarded = next.guarded;
  Comparison comparison(ctx, source, std::move(next), say);
  ASSIGN_OR_RETURN(SourceComparison found,
                   comparison.Run(root.handle, what.source));
  if (!what.repair) return found;
  std::span<const InodeId> gone = comparison.gone();
  if (!gone.empty()) found.deletion = MakeDurable(ctx.filesystem, source);
  if (!found.deletion.ok()) gone = {};
  if (found.repairable == 0 && gone.empty()) return found;
  // The look holds the database against every other connection.
  RETURN_IF_ERROR(db.Close());
  absl::StatusOr<sqlite3::Connection> writer = OpenCacheDatabase(what.cache_db);
  if (writer.ok()) {
    found.repair = MakeUnknown(*writer, comparison.repairs(), gone, guarded);
    found.cache_storage = writer->StorageFailure();
  } else {
    found.repair = writer.status();
  }
  if (!found.repair.ok()) return found;
  found.repaired = found.repairable;
  found.deleted_rows = std::ssize(gone);
  return found;
}

}  // namespace dcfs
