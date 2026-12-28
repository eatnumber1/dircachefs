// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "examples/loopback/loopback.h"

#include <dirent.h>
#include <fcntl.h>
#include <linux/limits.h>
#include <sys/mount.h>  // IWYU pragma: keep (MS_* macros)
#include <sys/resource.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/cleanup/cleanup.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/node_hash_map.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/time/time.h"
#include "bedrock/fd.h"
#include "bedrock/fork_split.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/termination_signals.h"
#include "examples/loopback/mount_request.h"
#include "examples/loopback/source_handles.h"
#include "fusewire/fuse_mount.h"
#include "fusewire/fuse_request.h"
#include "fusewire/fuse_wire.h"
#include "fusewire/init_choice.h"
#include "fusewire/proc_dir.h"
#include "fusewire/session_loop.h"

namespace loopback {
namespace {

namespace syscalls = ::dcfs::syscalls;
using ::dcfs::DirFd;
using ::dcfs::EntryReply;
using ::dcfs::FileDescriptor;
using ::dcfs::FuseRequest;
using ::dcfs::Load;
using ::dcfs::RequestHeader;

// The node id by which the kernel knows the root (FUSE_ROOT_ID).
constexpr uint64_t kRoot = 1;

using Identity = std::pair<dev_t, ino_t>;

// What the kernel knows an object of the source by. The O_PATH descriptor
// keeps the object's inode number from being given to another one for as long
// as the kernel may name it.
struct Node {
  FileDescriptor fd;
  Identity identity;
  uint32_t generation = 0;
  uint64_t lookups = 0;  // replies that named it, less what was forgotten
};

// The objects the kernel can name.
class Nodes {
 public:
  // `handles`, if there are any, find the objects of the root's file system.
  static absl::StatusOr<Nodes> Of(FileDescriptor root,
                                  std::optional<SourceHandles> handles) {
    ASSIGN_OR_RETURN(struct stat st, syscalls::fstat(root));
    return Nodes(std::move(root), Identity(st.st_dev, st.st_ino),
                 std::move(handles));
  }

  // Whether an object is found by its node id after the kernel forgot it, and
  // after this process has ended.
  bool Lasting() const { return handles_.has_value(); }

  const FileDescriptor &Object(uint64_t node) const {
    return nodes_.at(node).fd;
  }

  // The entry of `name` in `parent`, counted as one lookup. The kernel asks for
  // "." and ".." only to use a file handle: "." is the object itself, which it
  // may not know.
  absl::StatusOr<EntryReply> Lookup(uint64_t parent, std::string_view name) {
    if (name == ".") return Find(parent);
    ASSIGN_OR_RETURN(FileDescriptor fd,
                     syscalls::openat(Object(parent), name,
                                      O_PATH | O_NOFOLLOW | O_CLOEXEC));
    return Enter(std::move(fd));
  }

  // The entry of the object behind the O_PATH descriptor `fd`, counted as one
  // lookup.
  absl::StatusOr<EntryReply> Enter(FileDescriptor fd) {
    ASSIGN_OR_RETURN(struct stat st, syscalls::fstat(fd));
    Identity identity(st.st_dev, st.st_ino);
    auto known = by_identity_.find(identity);
    if (known == by_identity_.end()) {
      uint64_t node = 0;
      uint32_t generation = 0;
      if (handles_ && st.st_dev == device_) {
        ASSIGN_OR_RETURN(generation, SourceHandles::Generation(fd));
        node = st.st_ino;
      } else {
        node = next_++;
      }
      nodes_[node] = {
          .fd = std::move(fd), .identity = identity, .generation = generation};
      known = by_identity_.emplace(identity, node).first;
    }
    return Name(known->second, st);
  }

  // The entry of `node`, whose attributes are `st`, counted as one lookup.
  EntryReply Name(uint64_t node, const struct stat &st) {
    Node &named = nodes_.at(node);
    ++named.lookups;
    // No timeouts: the source can change without the kernel hearing of it.
    return EntryReply{.nodeid = node,
                      .generation = named.generation,
                      .attr = st,
                      .entry_timeout = absl::ZeroDuration(),
                      .attr_timeout = absl::ZeroDuration()};
  }

  void Forget(uint64_t node, uint64_t count) {
    auto known = nodes_.find(node);
    if (node == kRoot || known == nodes_.end()) return;
    known->second.lookups -= std::min(count, known->second.lookups);
    if (known->second.lookups > 0) return;
    by_identity_.erase(known->second.identity);
    nodes_.erase(known);
  }

 private:
  Nodes(FileDescriptor root, Identity identity,
        std::optional<SourceHandles> handles)
      : device_(identity.first), handles_(std::move(handles)) {
    // The kernel names the root without a lookup and never forgets it.
    nodes_[kRoot] = {.fd = std::move(root), .identity = identity};
    by_identity_[identity] = kRoot;
  }

  // The entry of an object that may be named by nothing but a file handle.
  absl::StatusOr<EntryReply> Find(uint64_t node) {
    if (auto known = nodes_.find(node); known != nodes_.end()) {
      ASSIGN_OR_RETURN(struct stat known_st, syscalls::fstat(known->second.fd));
      return Name(node, known_st);
    }
    if (!handles_) return dcfs::NotFoundErrorBuilder() << "node " << node;
    ASSIGN_OR_RETURN(FileDescriptor fd, handles_->Open(node));
    // Of a directory the kernel asks next what is above it, and opens it only
    // if that ends at the root. A file outside the source is served to whoever
    // makes up a handle of it, as by an NFS server without subtree_check: it
    // takes CAP_DAC_READ_SEARCH, or an NFS client.
    return Enter(std::move(fd));
  }

  dev_t device_;  // the root's
  std::optional<SourceHandles> handles_;
  absl::node_hash_map<uint64_t, Node> nodes_;
  absl::flat_hash_map<Identity, uint64_t> by_identity_;
  // The node id of the next object that has none of its own: with handles_, an
  // object of the root's file system has its inode number. This process gives
  // none twice, so such an entry needs no generation. An NFS client may still
  // hold a handle that an earlier process gave out, which must not name another
  // file now: nothing of that process is known, so each starts at random, above
  // every inode number of ext4 and low enough that it never reaches the end.
  uint64_t next_ = absl::Uniform<uint64_t>(
      absl::BitGen(), uint64_t{std::numeric_limits<uint32_t>::max()} + 1,
      std::numeric_limits<uint64_t>::max() / 2);
};

// The files and directories the kernel has open.
class OpenFiles {
 public:
  uint64_t Keep(FileDescriptor fd) {
    files_[next_] = std::move(fd);
    return next_++;
  }
  const FileDescriptor &Get(uint64_t handle) const { return files_.at(handle); }
  void Close(uint64_t handle) { files_.erase(handle); }

 private:
  absl::node_hash_map<uint64_t, FileDescriptor> files_;
  uint64_t next_ = 1;
};

// Runs `create` with the caller's umask, user and group, so that what it makes
// belongs to the caller (or to the group of a setgid directory). The kernel
// has checked the caller's permission already (default_permissions), so the
// capabilities that a change of the user takes away are taken back.
template <typename Create>
auto AsCaller(const RequestHeader &caller, mode_t umask, Create create)
    -> decltype(create()) {
  ASSIGN_OR_RETURN(syscalls::CapabilitySets sets, syscalls::capget());
  // Left to the source's file system, which applies it only where there is no
  // default ACL.
  syscalls::umask(umask);
  RETURN_IF_ERROR(syscalls::setfsgid(caller.gid));
  absl::Cleanup restore_group = [] {
    dcfs::LogIfFailed(syscalls::setfsgid(0), "root's group for file access");
  };
  RETURN_IF_ERROR(syscalls::setfsuid(caller.uid));
  absl::Cleanup restore_user = [] {
    dcfs::LogIfFailed(syscalls::setfsuid(0), "root's user for file access");
  };
  RETURN_IF_ERROR(syscalls::capset(sets));
  return create();
}

// The flags to open the source's file with, of those the caller gave. O_DIRECT
// goes: this daemon's buffers are not aligned. O_APPEND goes: each request says
// where it writes, and pwrite(2) on a descriptor with O_APPEND would append.
// So an append goes where the kernel believes the end is, and can overwrite
// what another writer has just appended to the source itself.
int SourceFlags(int flags) {
  return (flags & ~(O_DIRECT | O_APPEND)) | O_CLOEXEC;
}

// Opens the object behind an O_PATH descriptor.
absl::StatusOr<FileDescriptor> Reopen(const FileDescriptor &object,
                                      uint32_t flags) {
  return syscalls::open(
      dcfs::ProcFdPath(object),
      SourceFlags(static_cast<int>(flags) & ~(O_NOFOLLOW | O_CREAT | O_EXCL)));
}

timespec TimeToSet(bool set, bool set_now, uint64_t seconds,
                   uint32_t nanoseconds) {
  if (set_now) return {.tv_sec = 0, .tv_nsec = UTIME_NOW};
  if (!set) return {.tv_sec = 0, .tv_nsec = UTIME_OMIT};
  return {.tv_sec = static_cast<time_t>(seconds), .tv_nsec = nanoseconds};
}

// The changes in the order in which one does not undo another: a change of
// owner clears setuid bits, and a change of size sets the times.
absl::Status ApplyAttributes(const FileDescriptor &object,
                             const dcfs::SetattrRequest &r) {
  // An O_PATH descriptor takes no f*() call; its /proc link leads to the
  // object itself, a symbolic link included.
  std::string path = dcfs::ProcFdPath(object);
  const dcfs::AttrChanges &changes = r.changes;
  if (changes.uid || changes.gid) {
    constexpr uid_t kKeepUser = static_cast<uid_t>(-1);
    constexpr gid_t kKeepGroup = static_cast<gid_t>(-1);
    RETURN_IF_ERROR(
        syscalls::fchownat(object, "", changes.uid ? r.uid : kKeepUser,
                           changes.gid ? r.gid : kKeepGroup, AT_EMPTY_PATH));
  }
  if (changes.mode) RETURN_IF_ERROR(syscalls::chmod(path, r.mode));
  if (changes.size) {
    RETURN_IF_ERROR(syscalls::truncate(path, static_cast<int64_t>(r.size)));
  }
  if (changes.atime || changes.mtime || changes.atime_now ||
      changes.mtime_now) {
    std::array<timespec, 2> times = {
        TimeToSet(changes.atime, changes.atime_now, r.atime, r.atimensec),
        TimeToSet(changes.mtime, changes.mtime_now, r.mtime, r.mtimensec)};
    RETURN_IF_ERROR(syscalls::utimensat(DirFd::kCwd, path, times.data(), 0));
  }
  return absl::OkStatus();
}

// The entries of `directory` from `offset` (0 or an earlier entry's d_off) on,
// as many as fit in `size` bytes of a reply.
absl::StatusOr<std::vector<char>> Entries(const FileDescriptor &directory,
                                          size_t size, uint64_t offset) {
  RETURN_IF_ERROR(
      syscalls::lseek(directory, static_cast<int64_t>(offset), SEEK_SET)
          .status());
  std::vector<char> records(size);
  ASSIGN_OR_RETURN(int64_t read,
                   syscalls::getdents64(directory, records.data(), size));
  using Record = syscalls::linux_dirent64;
  std::vector<char> reply(size);
  dcfs::DirentWriter writer{std::span(reply)};
  std::span<const char> left =
      std::span(records).first(static_cast<size_t>(read));
  while (!left.empty()) {
    mode_t type = static_cast<mode_t>(
        DTTOIF(Load<unsigned char>(left.subspan(offsetof(Record, d_type)))));
    std::string_view name = left.subspan(offsetof(Record, d_name)).data();
    // A FUSE entry is larger than a getdents64 record, so the last ones may
    // not fit: the kernel asks for them from the last offset it got.
    if (!writer.Add(
            name, Load<uint64_t>(left.subspan(offsetof(Record, d_ino))), type,
            static_cast<uint64_t>(
                Load<int64_t>(left.subspan(offsetof(Record, d_off)))))) {
      break;
    }
    left =
        left.subspan(Load<uint16_t>(left.subspan(offsetof(Record, d_reclen))));
  }
  reply.resize(writer.size());
  return reply;
}

// Serves each request the session loop hands it. An operation returns why it
// failed, which Serve replies, or sends its own reply.
class Loopback final : public dcfs::RequestHandler {
 public:
  explicit Loopback(Nodes nodes) : nodes_(std::move(nodes)) {}

  void Serve(const dcfs::DecodedRequest &request,
             dcfs::ReplySink &sink) override {
    FuseRequest fr(sink, request);
    fr.ReplyFailureAndLogIfNotOk(std::visit(
        [&](const auto &body) { return Do(fr, request.header, body); },
        request.body));
  }

  bool AfterRequest() override { return false; }
  bool ForgetsFirst() const override { return false; }

  absl::StatusOr<dcfs::InitChoice> Init(const dcfs::InitOffer &offer) override {
    using enum dcfs::InitFlag;
    dcfs::InitGrants grants(offer);
    // Not READDIRPLUS, which would look up every name of a directory, for
    // attributes that are not kept.
    for (dcfs::InitFlag flag : {kAsyncRead, kBigWrites, kAutoInvalData,
                                kAsyncDio, kInitExt, kPosixAcl, kDontMask}) {
      grants.Grant(flag);
    }
    if (nodes_.Lasting()) grants.Grant(kExportSupport);
    // Without MAX_PAGES a request has 32 pages at most
    // (FUSE_DEFAULT_MAX_PAGES_PER_REQ).
    constexpr uint16_t kDefaultPages = 32;
    bool max_pages = grants.Grant(kMaxPages);
    uint16_t pages = max_pages ? dcfs::kMaxWritePages : kDefaultPages;
    return dcfs::InitChoice{
        .grants = grants,
        .limits = {
            .max_readahead = offer.max_readahead,
            .max_write = pages * static_cast<uint32_t>(syscalls::page_size()),
            .max_pages = max_pages ? pages : uint16_t{0},
            .time_gran = 1}};
  }

  void Destroy() override {}

 private:
  // An operation this file system has no function for. The kernel answers the
  // caller EOPNOTSUPP, or does without the operation (fuse(4), ENOSYS).
  template <typename Other>
  absl::Status Do(FuseRequest &fr, const RequestHeader & /*header*/,
                  const Other & /*r*/) {
    return fr.ReplyUnsupported();
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::LookupRequest &r) {
    return ReplyEntry(fr, header.nodeid, r.name);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::ForgetRequest &r) {
    nodes_.Forget(header.nodeid, r.nlookup);
    fr.ReplyNone();
    return absl::OkStatus();
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader & /*header*/,
                  const dcfs::BatchForgetRequest &r) {
    for (const dcfs::ForgetOne &one : r.forgets) {
      nodes_.Forget(one.nodeid, one.nlookup);
    }
    fr.ReplyNone();
    return absl::OkStatus();
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::GetattrRequest & /*r*/) {
    return ReplyAttr(fr, header.nodeid);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::SetattrRequest &r) {
    RETURN_IF_ERROR(ApplyAttributes(nodes_.Object(header.nodeid), r));
    return ReplyAttr(fr, header.nodeid);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::MkdirRequest &r) {
    RETURN_IF_ERROR(AsCaller(header, r.umask, [&] {
      return syscalls::mkdirat(nodes_.Object(header.nodeid), r.name, r.mode);
    }));
    return ReplyEntry(fr, header.nodeid, r.name);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::MknodRequest &r) {
    RETURN_IF_ERROR(AsCaller(header, r.umask, [&] {
      return syscalls::mknodat(nodes_.Object(header.nodeid), r.name, r.mode,
                               r.rdev);
    }));
    return ReplyEntry(fr, header.nodeid, r.name);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::SymlinkRequest &r) {
    RETURN_IF_ERROR(AsCaller(header, /*umask=*/0, [&] {
      return syscalls::symlinkat(r.target, nodes_.Object(header.nodeid),
                                 r.name);
    }));
    return ReplyEntry(fr, header.nodeid, r.name);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::ReadlinkRequest & /*r*/) {
    std::string target(PATH_MAX, '\0');
    ASSIGN_OR_RETURN(size_t size,
                     syscalls::readlinkat(nodes_.Object(header.nodeid), "",
                                          target.data(), target.size()));
    return fr.ReplyReadlink(std::string_view(target).substr(0, size));
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::LinkRequest &r) {
    RETURN_IF_ERROR(syscalls::linkat(nodes_.Object(r.oldnodeid), "",
                                     nodes_.Object(header.nodeid), r.newname,
                                     AT_EMPTY_PATH));
    return ReplyEntry(fr, header.nodeid, r.newname);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::UnlinkRequest &r) {
    RETURN_IF_ERROR(
        syscalls::unlinkat(nodes_.Object(header.nodeid), r.name, 0));
    return fr.ReplyErrno(0);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::RmdirRequest &r) {
    RETURN_IF_ERROR(
        syscalls::unlinkat(nodes_.Object(header.nodeid), r.name, AT_REMOVEDIR));
    return fr.ReplyErrno(0);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::RenameRequest &r) {
    RETURN_IF_ERROR(syscalls::renameat2(nodes_.Object(header.nodeid), r.oldname,
                                        nodes_.Object(r.newdir), r.newname,
                                        r.flags));
    return fr.ReplyErrno(0);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::CreateRequest &r) {
    return Create(fr, header, r.name, static_cast<int>(r.flags) | O_CREAT,
                  r.mode, r.umask);
  }
  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::TmpfileRequest &r) {
    return Create(fr, header, ".", static_cast<int>(r.flags) | O_TMPFILE,
                  r.mode, r.umask);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::OpenRequest &r) {
    return Open(fr, header.nodeid, r.flags);
  }
  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::OpendirRequest &r) {
    return Open(fr, header.nodeid, r.flags);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader & /*header*/,
                  const dcfs::ReleaseRequest &r) {
    files_.Close(r.fh);
    return fr.ReplyErrno(0);
  }
  absl::Status Do(FuseRequest &fr, const RequestHeader & /*header*/,
                  const dcfs::ReleasedirRequest &r) {
    files_.Close(r.fh);
    return fr.ReplyErrno(0);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader & /*header*/,
                  const dcfs::ReadRequest &r) {
    std::string data(r.size, '\0');
    size_t got = 0;
    // A short reply is the end of the file to the kernel, so only that ends
    // it.
    while (got < data.size()) {
      std::span<char> rest = std::span(data).subspan(got);
      ASSIGN_OR_RETURN(
          size_t n, syscalls::pread(files_.Get(r.fh), rest.data(), rest.size(),
                                    static_cast<int64_t>(r.offset + got)));
      if (n == 0) break;
      got += n;
    }
    return fr.ReplyBuf(std::string_view(data).substr(0, got));
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader & /*header*/,
                  const dcfs::WriteRequest &r) {
    ASSIGN_OR_RETURN(
        size_t n,
        syscalls::pwrite(files_.Get(r.fh), r.data.data(), r.data.size(),
                         static_cast<int64_t>(r.offset)));
    return fr.ReplyWrite(n);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader & /*header*/,
                  const dcfs::FallocateRequest &r) {
    RETURN_IF_ERROR(syscalls::fallocate(
        files_.Get(r.fh), static_cast<int>(r.mode),
        static_cast<int64_t>(r.offset), static_cast<int64_t>(r.length)));
    return fr.ReplyErrno(0);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader & /*header*/,
                  const dcfs::LseekRequest &r) {
    ASSIGN_OR_RETURN(int64_t offset,
                     syscalls::lseek(files_.Get(r.fh), r.offset,
                                     static_cast<int>(r.whence)));
    return fr.ReplyLseek(offset);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader & /*header*/,
                  const dcfs::FsyncRequest &r) {
    return Sync(fr, r.fh, r.datasync);
  }
  absl::Status Do(FuseRequest &fr, const RequestHeader & /*header*/,
                  const dcfs::FsyncdirRequest &r) {
    return Sync(fr, r.fh, r.datasync);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader & /*header*/,
                  const dcfs::ReaddirRequest &r) {
    ASSIGN_OR_RETURN(std::vector<char> entries,
                     Entries(files_.Get(r.fh), r.size, r.offset));
    return fr.ReplyBuf(std::string_view(entries.data(), entries.size()));
  }

  // An O_PATH descriptor takes no f*xattr(2) either: by its /proc link, as in
  // ApplyAttributes.
  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::SetxattrRequest &r) {
    RETURN_IF_ERROR(syscalls::setxattr(
        dcfs::ProcFdPath(nodes_.Object(header.nodeid)), r.name,
        dcfs::BlobOf(std::string_view(r.value.data(), r.value.size())),
        static_cast<int>(r.flags)));
    return fr.ReplyErrno(0);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::GetxattrRequest &r) {
    std::string value(r.size, '\0');
    ASSIGN_OR_RETURN(
        size_t size,
        syscalls::getxattr(dcfs::ProcFdPath(nodes_.Object(header.nodeid)),
                           r.name, value.data(), value.size()));
    return ReplyXattr(fr, value, size);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::ListxattrRequest &r) {
    std::string names(r.size, '\0');
    ASSIGN_OR_RETURN(
        size_t size,
        syscalls::listxattr(dcfs::ProcFdPath(nodes_.Object(header.nodeid)),
                            names.data(), names.size()));
    return ReplyXattr(fr, names, size);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::RemovexattrRequest &r) {
    RETURN_IF_ERROR(syscalls::removexattr(
        dcfs::ProcFdPath(nodes_.Object(header.nodeid)), r.name));
    return fr.ReplyErrno(0);
  }

  absl::Status Do(FuseRequest &fr, const RequestHeader &header,
                  const dcfs::StatfsRequest & /*r*/) {
    ASSIGN_OR_RETURN(struct statvfs st,
                     syscalls::fstatvfs(nodes_.Object(header.nodeid)));
    return fr.ReplyStatfs(st);
  }

  // Of a file with a name (`flags` with O_CREAT) and of one without
  // (O_TMPFILE, `name` then the directory itself).
  absl::Status Create(FuseRequest &fr, const RequestHeader &header,
                      std::string_view name, int flags, mode_t mode,
                      mode_t umask) {
    ASSIGN_OR_RETURN(FileDescriptor file, AsCaller(header, umask, [&] {
                       return syscalls::openat(
                           nodes_.Object(header.nodeid), name,
                           SourceFlags(flags) | O_NOFOLLOW, mode);
                     }));
    ASSIGN_OR_RETURN(
        FileDescriptor object,
        syscalls::open(dcfs::ProcFdPath(file), O_PATH | O_CLOEXEC));
    ASSIGN_OR_RETURN(EntryReply entry, nodes_.Enter(std::move(object)));
    uint64_t handle = files_.Keep(std::move(file));
    absl::Status sent = fr.ReplyCreate(entry, {.fh = handle, .backing_id = {}});
    if (!sent.ok()) {
      files_.Close(handle);
      nodes_.Forget(entry.nodeid, 1);
      return sent;
    }
    return absl::OkStatus();
  }

  // `value`, or its size `size` if the caller asked only for that, with an
  // empty buffer.
  static absl::Status ReplyXattr(FuseRequest &fr, std::string_view value,
                                 size_t size) {
    if (value.empty()) return fr.ReplyXattrSize(size);
    return fr.ReplyBuf(value.substr(0, size));
  }

  // Replies with the entry of `name`, whose lookup is taken back if the
  // kernel never got it.
  absl::Status ReplyEntry(FuseRequest &fr, uint64_t parent,
                          std::string_view name) {
    ASSIGN_OR_RETURN(EntryReply entry, nodes_.Lookup(parent, name));
    absl::Status sent = fr.ReplyEntry(entry);
    if (!sent.ok()) {
      nodes_.Forget(entry.nodeid, 1);
      return sent;
    }
    return absl::OkStatus();
  }

  absl::Status ReplyAttr(FuseRequest &fr, uint64_t node) {
    ASSIGN_OR_RETURN(struct stat st, syscalls::fstat(nodes_.Object(node)));
    return fr.ReplyAttr(st, absl::ZeroDuration());
  }

  absl::Status Open(FuseRequest &fr, uint64_t node, uint32_t flags) {
    ASSIGN_OR_RETURN(FileDescriptor file, Reopen(nodes_.Object(node), flags));
    uint64_t handle = files_.Keep(std::move(file));
    absl::Status sent = fr.ReplyOpen({.fh = handle, .backing_id = {}});
    if (!sent.ok()) {
      files_.Close(handle);
      return sent;
    }
    return absl::OkStatus();
  }

  absl::Status Sync(FuseRequest &fr, uint64_t handle, bool data_only) {
    const FileDescriptor &file = files_.Get(handle);
    RETURN_IF_ERROR(data_only ? syscalls::fdatasync(file)
                              : syscalls::fsync(file));
    return fr.ReplyErrno(0);
  }

  Nodes nodes_;
  OpenFiles files_;
};

// The call of mount(2) that `request` is, with the options `data`.
absl::Status CallMount(const MountRequest &request, const std::string &data) {
  return syscalls::mount(request.name.c_str(), request.mountpoint,
                         "fuse.loopback", request.flags, data.c_str());
}

// Mounts a FUSE file system of this type: the device it is served through.
absl::StatusOr<FileDescriptor> Mount(const MountRequest &request) {
  ASSIGN_OR_RETURN(FileDescriptor device,
                   syscalls::open(dcfs::kFuseDevice, O_RDWR | O_CLOEXEC));
  std::array<std::string, 2> options = {"default_permissions", "allow_other"};
  std::string data =
      dcfs::FuseMountData(options, syscalls::FuseDeviceOption(device),
                          syscalls::getuid(), syscalls::getgid());
  RETURN_IF_ERROR(CallMount(request, data));
  return device;
}

// Leaves the terminal, the directory and the standard streams of whoever
// started the program: they may wait for the streams' end.
absl::Status LeaveCaller() {
  RETURN_IF_ERROR(syscalls::setsid().status());
  RETURN_IF_ERROR(syscalls::chdir("/"));
  ASSIGN_OR_RETURN(FileDescriptor null, syscalls::open("/dev/null", O_RDWR));
  for (int fd : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
    RETURN_IF_ERROR(syscalls::dup2(null, fd));
  }
  return absl::OkStatus();
}

// Goes on in a child, and ends this process. The mount is there already: the
// kernel keeps what is asked of it until the child serves.
absl::Status GoToBackground() {
  return dcfs::ForkSplit(
             []() -> absl::StatusOr<bool> {
               RETURN_IF_ERROR(LeaveCaller());
               return true;
             },
             [](auto /*child*/) { return EXIT_SUCCESS; })
      .status();
}

// Lets this process hold open as many files as the kernel lets anyone
// (fs.nr_open): Nodes has a descriptor for every object the kernel remembers,
// and those are as many as its memory has room for.
absl::Status RaiseFileLimit() {
  ASSIGN_OR_RETURN(FileDescriptor file, syscalls::open("/proc/sys/fs/nr_open",
                                                       O_RDONLY | O_CLOEXEC));
  constexpr size_t kNumberSize = 32;  // more than the digits of any number
  std::array<char, kNumberSize> text = {};
  ASSIGN_OR_RETURN(size_t size, syscalls::read(file, text.data(), text.size()));
  rlim_t files = 0;
  if (!absl::SimpleAtoi(std::string_view(text.data(), size), &files)) {
    return dcfs::InternalErrorBuilder() << "fs.nr_open is not a number";
  }
  return syscalls::setrlimit(RLIMIT_NOFILE,
                             {.rlim_cur = files, .rlim_max = files});
}

}  // namespace

absl::Status Serve(const MountRequest &request) {
  if ((request.flags & MS_REMOUNT) != 0) {
    return CallMount(request, /*data=*/"");
  }
  RETURN_IF_ERROR(RaiseFileLimit());
  ASSIGN_OR_RETURN(
      FileDescriptor root,
      syscalls::open(request.source, O_PATH | O_DIRECTORY | O_CLOEXEC));
  ASSIGN_OR_RETURN(std::optional<SourceHandles> handles,
                   SourceHandles::Of(request.source));
  ASSIGN_OR_RETURN(Nodes nodes, Nodes::Of(std::move(root), std::move(handles)));
  Loopback fs(std::move(nodes));

  dcfs::TerminationFlag termination;
  dcfs::TerminationSignals handlers =
      dcfs::TerminationSignals::Install(termination);
  ASSIGN_OR_RETURN(FileDescriptor device, Mount(request));
  dcfs::DeviceMessageSource messages(device);
  dcfs::DeviceReplySink replies(device);
  uint64_t unique = 0;
  // Without /proc: this file system never asks whether its caller was killed.
  dcfs::SessionLoop loop(messages, unique, replies, fs, termination,
                         dcfs::ProcDir());
  absl::Status served =
      request.background ? GoToBackground() : absl::OkStatus();
  if (served.ok()) served = loop.Run();
  // After a signal or a failure the mount is still there. Whoever has a file
  // open in it gets ENOTCONN once the device is closed.
  if (!loop.DeviceGone()) {
    served.Update(syscalls::umount2(request.mountpoint, MNT_DETACH));
  }
  loop.Finish();
  return served;
}

}  // namespace loopback
