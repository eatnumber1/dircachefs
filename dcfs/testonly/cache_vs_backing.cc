// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/cache_vs_backing.h"

#include <asm-generic/errno.h>
#include <fcntl.h>
#include <linux/limits.h>
#include <linux/stat.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/btree_set.h"
#include "absl/container/fixed_array.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/dirents.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/file_handle.h"
#include "dcfs/inline_io.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/time_convert.h"
#include "ringwork/co.h"

namespace dcfs {
namespace {

using Names = absl::btree_set<std::string>;

// A dentry the cache holds as current (present or absent).
struct Dentry {
  InodeId parent = 0;
  std::string name;
  bool present = false;
  InodeId inode = 0;  // 0 of a listed one, and:
  std::optional<ListedAs> listed = std::nullopt;
};

// The object `id`'s row names, opened with `flags`: nullopt for a row with
// no handle, or where `ctx.mounts` holds no mount fd (a cache with no backing
// behind it), which this check cannot reach; the kernel's errors (ESTALE:
// the object is gone) as they come.
absl::StatusOr<std::optional<FileDescriptor>> OpenRow(Context &ctx, InodeId id,
                                                      int flags) {
  absl::StatusOr<FileHandle> handle = GetHandle(ctx, id);
  if (absl::IsNotFound(handle.status())) return std::nullopt;
  RETURN_IF_ERROR(handle.status());
  absl::StatusOr<FileDescriptor> fd = handle->OpenQuietly(ctx.mounts, flags);
  if (absl::IsNotFound(fd.status())) return std::nullopt;
  RETURN_IF_ERROR(fd.status());
  return *std::move(fd);
}

bool Stale(const absl::Status &status) {
  return StatusToErrno(status) == ESTALE;
}

// Where `cached` (a valid row) and `real` (its object's stat) differ, as
// " field row/object" items; empty if they agree. Not the access time: a
// read's is kept in the cache alone (ClockTest's
// ReaddirStampsTheAtimeInTheCacheOnly). Not the blocks: a delayed write's
// are allocated at writeback, after dcfs's last statx.
absl::StatusOr<std::string> AttrDifferences(const CachedAttr &cached,
                                            const struct stat &real) {
  std::string out;
  auto field = [&](std::string_view name, int64_t row, int64_t object) {
    if (row != object) absl::StrAppend(&out, " ", name, " ", row, "/", object);
  };
  field("mode", cached.st.st_mode, real.st_mode);
  field("nlink", static_cast<int64_t>(cached.st.st_nlink),
        static_cast<int64_t>(real.st_nlink));
  field("uid", cached.st.st_uid, real.st_uid);
  field("gid", cached.st.st_gid, real.st_gid);
  field("rdev", static_cast<int64_t>(cached.st.st_rdev),
        static_cast<int64_t>(real.st_rdev));
  field("size", cached.st.st_size, real.st_size);
  if (!cached.times.has_value()) {
    absl::StrAppend(&out, " times none/some");
    return out;
  }
  ASSIGN_OR_RETURN(absl::Time mtime, FromTimespec(real.st_mtim));
  ASSIGN_OR_RETURN(absl::Time ctime, FromTimespec(real.st_ctim));
  if (cached.times->mtime != mtime) {
    absl::StrAppend(&out, " mtime ", absl::FormatTime(cached.times->mtime), "/",
                    absl::FormatTime(mtime));
  }
  if (cached.times->ctime != ctime) {
    absl::StrAppend(&out, " ctime ", absl::FormatTime(cached.times->ctime), "/",
                    absl::FormatTime(ctime));
  }
  return out;
}

// The names in the directory `dir` (without "." and ".."), read with
// getdents64 from its start.
absl::StatusOr<Names> NamesIn(const FileDescriptor &dir) {
  Names names;
  // chosen: 32 KiB, room for many entries per call; the loop reads to the
  // end, so any size lists the same names.
  constexpr size_t kBufferBytes = 32768;
  absl::FixedArray<char> buf(kBufferBytes);
  while (true) {
    ASSIGN_OR_RETURN(ssize_t n, BackingGetdents64(dir, buf.data(), buf.size()));
    if (n == 0) break;
    RETURN_IF_ERROR(ForEachDirentName(
        std::span<const char>(buf).first(static_cast<size_t>(n)),
        [&](std::string_view name) { names.emplace(name); }));
  }
  return names;
}

// The ids that one-column `sql` selects.
absl::StatusOr<std::vector<InodeId>> Ids(Context &ctx, std::string_view sql) {
  std::vector<InodeId> ids;
  ASSIGN_OR_RETURN(sqlite3::Statement * stmt, ctx.db.Prepared(sql));
  RETURN_IF_ERROR(stmt->ForEachRow([&](sqlite3::Statement &row) {
    ids.push_back(row.Column<int64_t>(0));
    return absl::OkStatus();
  }));
  return ids;
}

// A row whose attributes are valid: its object exists (its handle opens),
// is the row's inode, and has the row's attributes (AttrDifferences).
absl::Status CheckAttributes(Context &ctx, std::vector<std::string> &found) {
  ASSIGN_OR_RETURN(
      std::vector<InodeId> ids,
      Ids(ctx, "SELECT id FROM inodes WHERE attrs_valid = 1 ORDER BY id"));
  for (InodeId id : ids) {
    ASSIGN_OR_RETURN(CachedAttr cached, GetAttr(ctx, id));
    absl::StatusOr<std::optional<FileDescriptor>> fd =
        OpenRow(ctx, id, O_PATH | O_NOFOLLOW);
    if (Stale(fd.status())) {
      found.push_back(absl::StrCat(
          "row ", id, ": valid attributes of an object that is gone (ESTALE)"));
      continue;
    }
    RETURN_IF_ERROR(fd.status());
    if (!fd->has_value()) continue;
    ASSIGN_OR_RETURN(struct stat real, BackingFstat(**fd));
    if (static_cast<uint64_t>(real.st_ino) != cached.backing_ino) {
      found.push_back(absl::StrCat("row ", id, ": its handle reaches inode ",
                                   real.st_ino, ", the row says ",
                                   cached.backing_ino));
      continue;
    }
    ASSIGN_OR_RETURN(std::string diff, AttrDifferences(cached, real));
    if (!diff.empty()) {
      found.push_back(
          absl::StrCat("row ", id,
                       ": valid attributes the object does not have "
                       "(row/object):",
                       diff));
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<std::vector<Dentry>> CurrentDentries(Context &ctx) {
  // The columns of the statement.
  constexpr int kInode = 3;
  constexpr int kIno = 4;
  constexpr int kType = 5;
  std::vector<Dentry> dentries;
  ASSIGN_OR_RETURN(
      sqlite3::Statement * stmt,
      ctx.db.Prepared("SELECT parent, name, state != 'absent', inode, d_ino, "
                      "d_type FROM dentries WHERE state IN ('present', "
                      "'absent') OR d_ino IS NOT NULL ORDER BY parent, name"));
  RETURN_IF_ERROR(
      stmt->ForEachRow([&](sqlite3::Statement &row) -> absl::Status {
        ASSIGN_OR_RETURN(bool present, row.ColumnInRange<bool>(2));
        Dentry d = {.parent = row.Column<int64_t>(0),
                    .name = row.Column<std::string>(1),
                    .present = present};
        if (!row.ColumnIsNull(kInode)) d.inode = row.Column<int64_t>(kInode);
        if (!row.ColumnIsNull(kIno)) {
          d.listed = {.ino = row.Column<uint64_t>(kIno)};
          if (!row.ColumnIsNull(kType)) {
            d.listed->type = static_cast<mode_t>(row.Column<int64_t>(kType));
          }
        }
        dentries.push_back(std::move(d));
        return absl::OkStatus();
      }));
  return dentries;
}

// A listed name, `name` of the directory `dir`, which has `st`: it has the
// number and the type that its row says.
absl::Status CheckListed(const FileDescriptor &dir, std::string_view name,
                         const ListedAs &listed, const struct stat &st,
                         std::string_view where,
                         std::vector<std::string> &found) {
  // (Of a mountpoint the directory says the covered inode: not compared.)
  ASSIGN_OR_RETURN(struct statx there,
                   BackingStatx(dir, name, AT_SYMLINK_NOFOLLOW, 0));
  if ((there.stx_attributes & STATX_ATTR_MOUNT_ROOT) != 0) {
    return absl::OkStatus();
  }
  mode_t type = st.st_mode & S_IFMT;
  if (st.st_ino != listed.ino || (listed.type != 0 && type != listed.type)) {
    found.push_back(absl::StrCat(where, ": listed as inode ", listed.ino,
                                 " of type ", absl::Hex(listed.type),
                                 ", the directory's name is inode ", st.st_ino,
                                 " of mode ", absl::Hex(st.st_mode)));
  }
  return absl::OkStatus();
}

// One current dentry: a present one names an object its directory holds
// under that name (the same inode number); a listed one, a name that its
// directory has, with the number and the type that it says; an absent one, a
// name its directory does not hold.
absl::Status CheckDentry(Context &ctx, const Dentry &d,
                         std::vector<std::string> &found) {
  std::string where =
      absl::StrCat("dentry ", d.parent, "/\"", EscapeBytes(d.name), "\"");
  absl::StatusOr<std::optional<FileDescriptor>> dir =
      OpenRow(ctx, d.parent, O_PATH | O_DIRECTORY);
  if (Stale(dir.status())) {
    found.push_back(absl::StrCat(where, " (", d.present ? "present" : "absent",
                                 "): its directory is gone (ESTALE)"));
    return absl::OkStatus();
  }
  RETURN_IF_ERROR(dir.status());
  if (!dir->has_value()) return absl::OkStatus();
  absl::StatusOr<struct stat> st =
      BackingFstatat(**dir, d.name, AT_SYMLINK_NOFOLLOW);
  if (!st.ok() && StatusToErrno(st.status()) != ENOENT) return st.status();
  if (!d.present) {
    if (st.ok()) {
      found.push_back(
          absl::StrCat(where, ": absent, but the directory holds it"));
    }
    return absl::OkStatus();
  }
  if (!st.ok()) {
    found.push_back(absl::StrCat(where, ": present (row ", d.inode,
                                 "), but the directory does not hold it (",
                                 st.status().ToString(), ")"));
    return absl::OkStatus();
  }
  if (d.listed.has_value()) {
    return CheckListed(**dir, d.name, *d.listed, *st, where, found);
  }
  // The row's own object: a name now holding another object of the same
  // inode number (a number the filesystem reused) is caught here.
  absl::StatusOr<std::optional<FileDescriptor>> object =
      OpenRow(ctx, d.inode, O_PATH | O_NOFOLLOW);
  if (Stale(object.status())) {
    found.push_back(absl::StrCat(where, ": names row ", d.inode,
                                 ", whose object is gone (ESTALE)"));
    return absl::OkStatus();
  }
  RETURN_IF_ERROR(object.status());
  ASSIGN_OR_RETURN(CachedAttr child, GetAttr(ctx, d.inode));
  if (static_cast<uint64_t>(st->st_ino) != child.backing_ino) {
    found.push_back(absl::StrCat(
        where, ": names row ", d.inode, " (inode ", child.backing_ino,
        "), the directory's name is inode ", st->st_ino));
  }
  return absl::OkStatus();
}

// A directory whose listing is complete: every name its backing directory
// holds has a dentry that is not absent (some may be unknown: Readdir reads
// those).
absl::Status CheckListings(Context &ctx, std::vector<std::string> &found) {
  absl::flat_hash_map<InodeId, Names> known;
  ASSIGN_OR_RETURN(
      sqlite3::Statement * names,
      ctx.db.Prepared("SELECT parent, name FROM dentries WHERE state != "
                      "'absent'"));
  RETURN_IF_ERROR(names->ForEachRow([&](sqlite3::Statement &row) {
    known[row.Column<int64_t>(0)].insert(row.Column<std::string>(1));
    return absl::OkStatus();
  }));
  ASSIGN_OR_RETURN(std::vector<InodeId> complete,
                   Ids(ctx,
                       "SELECT inode FROM directories WHERE "
                       "children_complete = 1 ORDER BY inode"));
  for (InodeId id : complete) {
    absl::StatusOr<std::optional<FileDescriptor>> dir =
        OpenRow(ctx, id, O_RDONLY | O_DIRECTORY);
    if (Stale(dir.status())) {
      found.push_back(
          absl::StrCat("directory ", id,
                       ": a complete listing of a directory that is "
                       "gone (ESTALE)"));
      continue;
    }
    RETURN_IF_ERROR(dir.status());
    if (!dir->has_value()) continue;
    ASSIGN_OR_RETURN(Names real, NamesIn(**dir));
    for (const std::string &name : real) {
      if (known[id].contains(name)) continue;
      found.push_back(absl::StrCat("directory ", id, ": complete, but \"",
                                   EscapeBytes(name),
                                   "\" on the backing has no dentry or an "
                                   "absent one"));
    }
  }
  return absl::OkStatus();
}

// ReadXattrFdSized, for a caller that is no coroutine.
absl::StatusOr<std::optional<XattrBytes>> ReadXattrAtOnce(
    const FileDescriptor &fd, std::string_view name, size_t size) {
  AssertMayWaitForDisk();
  InlineIo io;
  co::Request<absl::StatusOr<std::optional<XattrBytes>>> request(
      io, ReadXattrFdSized(fd, name, size));
  return AnswerAtOnce(io, request);
}

// The value of `name` on `fd`'s object, or nullopt if it has none: read as
// dcfs reads it, through any descriptor, O_PATH and a symlink's included
// (backing.h's ReadXattrFdSized: /proc/self/fd).
absl::StatusOr<std::optional<std::string>> XattrValue(const FileDescriptor &fd,
                                                      std::string_view name) {
  ASSIGN_OR_RETURN(std::optional<XattrBytes> sized,
                   ReadXattrAtOnce(fd, name, 0));
  if (!sized.has_value()) return std::nullopt;
  if (sized->length == 0) return std::string();
  ASSIGN_OR_RETURN(std::optional<XattrBytes> read,
                   ReadXattrAtOnce(fd, name, sized->length));
  if (!read.has_value()) return std::nullopt;
  return std::move(read->bytes);
}

// The names of `fd`'s object's extended attributes, read as dcfs reads them
// (ListXattrsFdSized).
absl::StatusOr<Names> XattrNames(const FileDescriptor &fd) {
  AssertMayWaitForDisk();
  ASSIGN_OR_RETURN(XattrBytes sized, ListXattrsFdSized(fd, 0));
  Names names;
  if (sized.length == 0) return names;
  ASSIGN_OR_RETURN(XattrBytes list, ListXattrsFdSized(fd, sized.length));
  // Each name is followed by a NUL (listxattr(2)).
  for (std::string_view rest = list.bytes; !rest.empty();) {
    size_t end = rest.find('\0');
    if (end == std::string_view::npos) {
      return absl::DataLossError("listxattr: a name without its NUL");
    }
    names.emplace(rest.substr(0, end));
    rest.remove_prefix(end + 1);
  }
  return names;
}

// A cached extended attribute of row `inode`.
struct Xattr {
  std::string name;
  bool present = false;
  std::string value;
};

// One row's cached extended attributes, `xattrs`, against the open object
// `fd`: a present one has the object's value; an absent one is a name the
// object lacks; with `complete` (xattrs_complete), every name the object
// has is in `known` (a present or unknown row).
absl::Status CheckXattrsOf(InodeId id, const FileDescriptor &fd,
                           const std::vector<Xattr> &xattrs, bool complete,
                           const Names &known,
                           std::vector<std::string> &found) {
  for (const Xattr &x : xattrs) {
    ASSIGN_OR_RETURN(std::optional<std::string> real, XattrValue(fd, x.name));
    std::string where =
        absl::StrCat("xattr ", id, "/\"", EscapeBytes(x.name), "\"");
    if (!real.has_value()) {
      if (x.present) {
        found.push_back(absl::StrCat(where, ": present, the object has none"));
      }
    } else if (!x.present) {
      found.push_back(absl::StrCat(where, ": absent, the object has it"));
    } else if (*real != x.value) {
      found.push_back(absl::StrCat(where, ": present (", x.value.size(),
                                   " bytes), the object's value differs (",
                                   real->size(), " bytes)"));
    }
  }
  if (!complete) return absl::OkStatus();
  ASSIGN_OR_RETURN(Names real, XattrNames(fd));
  for (const std::string &name : real) {
    if (known.contains(name)) continue;
    found.push_back(
        absl::StrCat("row ", id, ": xattrs complete, but the object's \"",
                     EscapeBytes(name), "\" has no present or unknown row"));
  }
  return absl::OkStatus();
}

// The rows' cached extended attributes (CheckXattrsOf), each object
// opened O_PATH, a symlink's included.
absl::Status CheckXattrs(Context &ctx, std::vector<std::string> &found) {
  absl::flat_hash_map<InodeId, std::vector<Xattr>> current;
  absl::flat_hash_map<InodeId, Names> known;
  ASSIGN_OR_RETURN(sqlite3::Statement * rows,
                   ctx.db.Prepared("SELECT inode, name, state, value FROM "
                                   "xattrs ORDER BY inode, name"));
  RETURN_IF_ERROR(rows->ForEachRow([&](sqlite3::Statement &row) {
    InodeId id = row.Column<int64_t>(0);
    std::string name = row.Column<std::string>(1);
    std::string state = row.Column<std::string>(2);
    if (state != "absent") known[id].insert(name);
    if (state == "unknown") return absl::OkStatus();
    current[id].push_back({.name = std::move(name),
                           .present = state == "present",
                           .value = state == "present"
                                        ? row.Column<std::string>(3)
                                        : std::string()});
    return absl::OkStatus();
  }));
  ASSIGN_OR_RETURN(std::vector<InodeId> complete,
                   Ids(ctx,
                       "SELECT id FROM inodes WHERE xattrs_complete = 1 "
                       "ORDER BY id"));
  absl::btree_set<InodeId> ids(complete.begin(), complete.end());
  for (const auto &[id, xattrs] : current) ids.insert(id);
  for (InodeId id : ids) {
    absl::StatusOr<std::optional<FileDescriptor>> fd =
        OpenRow(ctx, id, O_PATH | O_NOFOLLOW);
    // Gone: the attribute and name checks say so.
    if (Stale(fd.status())) continue;
    RETURN_IF_ERROR(fd.status());
    if (!fd->has_value()) continue;
    RETURN_IF_ERROR(CheckXattrsOf(id, **fd, current[id],
                                  absl::c_binary_search(complete, id),
                                  known[id], found));
  }
  return absl::OkStatus();
}

// A cached symlink target is the object's (readlinkat of its O_PATH
// descriptor and an empty path).
absl::Status CheckSymlinks(Context &ctx, std::vector<std::string> &found) {
  std::vector<std::pair<InodeId, std::string>> targets;
  ASSIGN_OR_RETURN(sqlite3::Statement * rows,
                   ctx.db.Prepared("SELECT inode, target FROM symlinks "
                                   "ORDER BY inode"));
  RETURN_IF_ERROR(rows->ForEachRow([&](sqlite3::Statement &row) {
    targets.emplace_back(row.Column<int64_t>(0), row.Column<std::string>(1));
    return absl::OkStatus();
  }));
  for (const auto &[id, target] : targets) {
    absl::StatusOr<std::optional<FileDescriptor>> fd =
        OpenRow(ctx, id, O_PATH | O_NOFOLLOW);
    if (Stale(fd.status())) continue;  // the attribute checks say so
    RETURN_IF_ERROR(fd.status());
    if (!fd->has_value()) continue;
    // PATH_MAX bytes and one more: a target that fills the buffer was cut.
    absl::FixedArray<char> buf(PATH_MAX + 1);
    ASSIGN_OR_RETURN(size_t n,
                     BackingReadlinkat(**fd, "", buf.data(), buf.size()));
    std::string_view real(buf.data(), n);
    if (real != target) {
      found.push_back(absl::StrCat("symlink ", id, ": target \"",
                                   EscapeBytes(target), "\", the object's \"",
                                   EscapeBytes(real), "\""));
    }
  }
  return absl::OkStatus();
}

}  // namespace

absl::StatusOr<std::vector<std::string>> CacheDisagreements(Context &ctx) {
  std::vector<std::string> found;
  RETURN_IF_ERROR(CheckAttributes(ctx, found));
  ASSIGN_OR_RETURN(std::vector<Dentry> dentries, CurrentDentries(ctx));
  for (const Dentry &d : dentries) {
    RETURN_IF_ERROR(CheckDentry(ctx, d, found));
  }
  RETURN_IF_ERROR(CheckListings(ctx, found));
  RETURN_IF_ERROR(CheckXattrs(ctx, found));
  RETURN_IF_ERROR(CheckSymlinks(ctx, found));
  return found;
}

}  // namespace dcfs
