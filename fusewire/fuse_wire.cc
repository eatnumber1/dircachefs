// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "fusewire/fuse_wire.h"

#include <linux/fuse.h>
#include <sys/stat.h>
#include <sys/statvfs.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"

// The header is //third_party/linux_uapi's, protocol 7.46, and not the
// sysroot's 7.41: both define _LINUX_FUSE_H, so a translation unit that
// included the sysroot's first would get the older one.
namespace dcfs {
namespace {

// //third_party/linux_uapi's header is exactly the protocol dcfs speaks: a
// newer pin grows structs the decoder takes at their exact size, so it must
// come with a new kFuseProtocolMinor and the code for it.
static_assert(FUSE_KERNEL_VERSION == kFuseProtocolMajor &&
                  FUSE_KERNEL_MINOR_VERSION == kFuseProtocolMinor,
              "fusewire/fuse_wire.cc needs the pinned header, protocol 7.46");

static_assert(sizeof(fuse_in_header) == kFuseInHeaderSize);
static_assert(sizeof(fuse_out_header) == kFuseOutHeaderSize);
static_assert(sizeof(fuse_entry_out) == kFuseEntryOutSize);
static_assert(sizeof(fuse_attr_out) == kFuseAttrOutSize);
static_assert(sizeof(fuse_open_out) == kFuseOpenOutSize);
static_assert(sizeof(fuse_write_out) == kFuseEightByteOutSize);
static_assert(sizeof(fuse_copy_file_range_out) == kFuseEightByteOutSize);
static_assert(sizeof(fuse_lseek_out) == kFuseEightByteOutSize);
static_assert(sizeof(fuse_getxattr_out) == kFuseEightByteOutSize);
static_assert(sizeof(fuse_statfs_out) == kFuseStatfsOutSize);
static_assert(sizeof(fuse_ioctl_out) == kFuseIoctlOutSize);
static_assert(sizeof(fuse_init_out) == kFuseInitOutSize);
static_assert(sizeof(fuse_write_in) == kFuseWriteInSize);
static_assert(sizeof(fuse_notify_inval_inode_out) + kFuseOutHeaderSize ==
              kFuseInvalInodeSize);
static_assert(FUSE_NAME_OFFSET == DirentWriter::Size(0));
static_assert(FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET_DIRENTPLUS) ==
              DirentWriter::PlusSize(0));
static_assert(FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + 1) == DirentWriter::Size(1));

static_assert(static_cast<uint64_t>(InitFlag::kAsyncRead) == FUSE_ASYNC_READ);
static_assert(static_cast<uint64_t>(InitFlag::kExportSupport) ==
              FUSE_EXPORT_SUPPORT);
static_assert(static_cast<uint64_t>(InitFlag::kBigWrites) == FUSE_BIG_WRITES);
static_assert(static_cast<uint64_t>(InitFlag::kDontMask) == FUSE_DONT_MASK);
static_assert(static_cast<uint64_t>(InitFlag::kAutoInvalData) ==
              FUSE_AUTO_INVAL_DATA);
static_assert(static_cast<uint64_t>(InitFlag::kDoReaddirplus) ==
              FUSE_DO_READDIRPLUS);
static_assert(static_cast<uint64_t>(InitFlag::kReaddirplusAuto) ==
              FUSE_READDIRPLUS_AUTO);
static_assert(static_cast<uint64_t>(InitFlag::kAsyncDio) == FUSE_ASYNC_DIO);
static_assert(static_cast<uint64_t>(InitFlag::kPosixAcl) == FUSE_POSIX_ACL);
static_assert(static_cast<uint64_t>(InitFlag::kMaxPages) == FUSE_MAX_PAGES);
static_assert(static_cast<uint64_t>(InitFlag::kCacheSymlinks) ==
              FUSE_CACHE_SYMLINKS);
static_assert(static_cast<uint64_t>(InitFlag::kHandleKillprivV2) ==
              FUSE_HANDLE_KILLPRIV_V2);
static_assert(static_cast<uint64_t>(InitFlag::kInitExt) == FUSE_INIT_EXT);
static_assert(static_cast<uint64_t>(InitFlag::kPassthrough) ==
              FUSE_PASSTHROUGH);

// fuse_init_in's flags2 and fuse_init_out's are the upper half of the
// 64-bit flags (FUSE_INIT_EXT's comment in the header).
constexpr int kFlags2Shift = 32;

// The largest nanoseconds of a timeout: libfuse's longest
// (lib/fuse_lowlevel.c:calc_timeout_nsec, libfuse 3.18.2).
constexpr uint32_t kLargestNanoseconds = 999'999'999;

// fuse_dirent::type is the DT_* value, the S_IFMT bits of the mode shifted
// down (libfuse's fuse_add_direntry: (st_mode & S_IFMT) >> 12).
constexpr int kDirentTypeShift = 12;

// Writes `value`, a struct of the wire, to the front of `bytes`. It has no
// padding of the compiler's, whose bytes `= {}` need not set: so each byte that
// goes to the kernel is a field's, which the encoder's `= {}` has set.
template <typename T>
void StoreWire(std::span<char> bytes, const T &value) {
  static_assert(std::has_unique_object_representations_v<T>);
  Store(bytes, value);
}

template <size_t kSize, typename T>
WireBytes<kSize> Bytes(const T &value) {
  static_assert(sizeof(T) == kSize);
  WireBytes<kSize> out;
  StoreWire(out, value);
  return out;
}

// convert_stat of libfuse (lib/fuse_lowlevel.c, libfuse 3.18.2): rdev is
// the low 32 bits of glibc's dev_t, as libfuse's assignment truncates it,
// and times are cast to the wire's unsigned fields. flags stays 0 (no
// FUSE_ATTR_SUBMOUNT).
fuse_attr ToFuseAttr(const struct stat &st) {
  fuse_attr attr = {};
  attr.ino = st.st_ino;
  attr.mode = st.st_mode;
  attr.nlink = static_cast<uint32_t>(st.st_nlink);
  attr.uid = st.st_uid;
  attr.gid = st.st_gid;
  attr.rdev = static_cast<uint32_t>(st.st_rdev);
  attr.size = static_cast<uint64_t>(st.st_size);
  attr.blksize = static_cast<uint32_t>(st.st_blksize);
  attr.blocks = static_cast<uint64_t>(st.st_blocks);
  attr.atime = static_cast<uint64_t>(st.st_atim.tv_sec);
  attr.mtime = static_cast<uint64_t>(st.st_mtim.tv_sec);
  attr.ctime = static_cast<uint64_t>(st.st_ctim.tv_sec);
  attr.atimensec = static_cast<uint32_t>(st.st_atim.tv_nsec);
  attr.mtimensec = static_cast<uint32_t>(st.st_mtim.tv_nsec);
  attr.ctimensec = static_cast<uint32_t>(st.st_ctim.tv_nsec);
  return attr;
}

fuse_entry_out ToEntryOut(const EntryReply &entry) {
  fuse_entry_out out = {};
  out.nodeid = entry.nodeid;
  out.generation = entry.generation;
  WireTimeout entry_valid = ToWireTimeout(entry.entry_timeout);
  out.entry_valid = entry_valid.seconds;
  out.entry_valid_nsec = entry_valid.nanoseconds;
  WireTimeout attr_valid = ToWireTimeout(entry.attr_timeout);
  out.attr_valid = attr_valid.seconds;
  out.attr_valid_nsec = attr_valid.nanoseconds;
  out.attr = ToFuseAttr(entry.attr);
  return out;
}

// fill_open of libfuse, for the one flag dcfs sets.
fuse_open_out ToOpenOut(const OpenReply &open) {
  fuse_open_out out = {};
  out.fh = open.fh;
  if (open.backing_id.has_value()) {
    out.backing_id = *open.backing_id;
    out.open_flags |= FOPEN_PASSTHROUGH;
  }
  return out;
}

uint32_t DirentType(mode_t mode) { return (mode & S_IFMT) >> kDirentTypeShift; }

// ---- Decoding ----

// A refusal of a message from the kernel (the header's comment).
absl::Status Malformed(uint32_t opcode, std::string_view what) {
  return ProducedErrnoToStatus(
      EIO, absl::StrCat("malformed FUSE message, opcode ", opcode, ": ", what));
}

// Reads the arguments that follow fuse_in_header, front to back, each read
// checked against what is left.
class ArgReader {
 public:
  ArgReader(uint32_t opcode, std::span<const char> args)
      : opcode_(opcode), rest_(args) {}

  // The opcode header `T`, whole.
  template <typename T>
  absl::StatusOr<T> Struct() {
    return Prefix<T>(sizeof(T));
  }

  // The opcode header `T` of a request that has nothing after it, whole,
  // and whatever follows it ignored: a later kernel's growth of `T` at its
  // end, which the kernel sends to a daemon of any minor where nothing
  // follows the struct (fuse_read_in grew at 7.9 with no
  // FUSE_COMPAT_*_IN_SIZE: include/uapi/linux/fuse.h, Linux v7.3-rc7), and
  // whose prefix libfuse 3.18.2 reads.
  // Read, not pinned: what a later kernel may add is in none we can run.
  template <typename T>
  absl::StatusOr<T> LastStruct() {
    ASSIGN_OR_RETURN(T value, Struct<T>());
    rest_ = {};
    return value;
  }

  // The first `size` bytes of `T` (an opcode header the kernel sends cut
  // short), the rest of it zero.
  template <typename T>
  absl::StatusOr<T> Prefix(size_t size) {
    static_assert(std::is_trivially_copyable_v<T>);
    if (rest_.size() < size) {
      return Malformed(opcode_, absl::StrCat("opcode header of ", rest_.size(),
                                             " bytes, not ", size));
    }
    std::array<char, sizeof(T)> bytes = {};
    absl::c_copy(rest_.first(size), bytes.begin());
    rest_ = rest_.subspan(size);
    return std::bit_cast<T>(bytes);
  }

  // A name and its NUL.
  absl::StatusOr<std::string_view> Name() {
    std::string_view rest(rest_.data(), rest_.size());
    size_t nul = rest.find('\0');
    if (nul == std::string_view::npos) {
      return Malformed(opcode_, "a name without its NUL");
    }
    rest_ = rest_.subspan(nul + 1);
    return rest.substr(0, nul);
  }

  // The next `size` bytes.
  absl::StatusOr<std::span<const char>> Data(size_t size) {
    if (rest_.size() != size) {
      return Malformed(opcode_, absl::StrCat("payload of ", rest_.size(),
                                             " bytes, not ", size));
    }
    std::span<const char> data = rest_;
    rest_ = {};
    return data;
  }

  // Nothing is left.
  absl::Status End() const {
    if (!rest_.empty()) {
      return Malformed(opcode_,
                       absl::StrCat(rest_.size(), " bytes past the end"));
    }
    return absl::OkStatus();
  }

  std::span<const char> rest() const { return rest_; }

 private:
  uint32_t opcode_;
  std::span<const char> rest_;
};

// `value`, if the reader has nothing left after it.
template <typename T>
absl::StatusOr<RequestBody> Ended(const ArgReader &reader, T value) {
  RETURN_IF_ERROR(reader.End());
  return RequestBody(std::move(value));
}

// The FATTR_* bits AttrChanges names one by one.
constexpr uint32_t kNamedAttrBits = FATTR_MODE | FATTR_UID | FATTR_GID |
                                    FATTR_SIZE | FATTR_ATIME | FATTR_MTIME |
                                    FATTR_ATIME_NOW | FATTR_MTIME_NOW |
                                    FATTR_CTIME | FATTR_KILL_SUIDGID;
// The valid bits that are no change: FATTR_FH is SetattrRequest::fh, and
// FATTR_LOCKOWNER is dropped, as libfuse drops it
// (lib/fuse_lowlevel.c:_do_setattr, libfuse 3.18.2).
constexpr uint32_t kNoChangeAttrBits = FATTR_FH | FATTR_LOCKOWNER;

AttrChanges ToAttrChanges(uint32_t valid) {
  return {.mode = (valid & FATTR_MODE) != 0,
          .uid = (valid & FATTR_UID) != 0,
          .gid = (valid & FATTR_GID) != 0,
          .size = (valid & FATTR_SIZE) != 0,
          .atime = (valid & FATTR_ATIME) != 0,
          .mtime = (valid & FATTR_MTIME) != 0,
          .atime_now = (valid & FATTR_ATIME_NOW) != 0,
          .mtime_now = (valid & FATTR_MTIME_NOW) != 0,
          .ctime = (valid & FATTR_CTIME) != 0,
          .kill_suidgid = (valid & FATTR_KILL_SUIDGID) != 0,
          .unnamed_bits = (valid & ~(kNamedAttrBits | kNoChangeAttrBits)) != 0};
}

// INIT comes before any version is agreed, so a kernel newer than the
// header may send a longer fuse_init_in: its prefix is read and the rest
// ignored, as libfuse does (lib/fuse_lowlevel.c:_do_init reads the fields
// by pointer, libfuse 3.18.2). A shorter one is refused like any other.
absl::StatusOr<RequestBody> DecodeInit(ArgReader &reader) {
  ASSIGN_OR_RETURN(auto in, reader.Struct<fuse_init_in>());
  uint64_t flags = in.flags;
  if ((flags & FUSE_INIT_EXT) != 0) {
    flags |= static_cast<uint64_t>(in.flags2) << kFlags2Shift;
  }
  return RequestBody(InitRequest{.offer = {.major = in.major,
                                           .minor = in.minor,
                                           .max_readahead = in.max_readahead,
                                           .flags = flags}});
}

absl::StatusOr<RequestBody> DecodeBatchForget(ArgReader &reader,
                                              uint32_t opcode) {
  ASSIGN_OR_RETURN(auto in, reader.Struct<fuse_batch_forget_in>());
  std::span<const char> array = reader.rest();
  if (array.size() != size_t{in.count} * sizeof(fuse_forget_one)) {
    return Malformed(opcode,
                     absl::StrCat("a batch of ", in.count, " forgets in ",
                                  array.size(), " bytes"));
  }
  BatchForgetRequest batch;
  batch.forgets.reserve(in.count);
  for (size_t i = 0; i < in.count; ++i) {
    auto one =
        Load<fuse_forget_one>(array.subspan(i * sizeof(fuse_forget_one)));
    batch.forgets.push_back({.nodeid = one.nodeid, .nlookup = one.nlookup});
  }
  return RequestBody(std::move(batch));
}

absl::StatusOr<RequestBody> DecodeSetattr(ArgReader &reader) {
  ASSIGN_OR_RETURN(auto in, reader.LastStruct<fuse_setattr_in>());
  SetattrRequest request = {.changes = ToAttrChanges(in.valid),
                            .fh = std::nullopt,
                            .mode = in.mode,
                            .uid = in.uid,
                            .gid = in.gid,
                            .size = in.size,
                            .atime = in.atime,
                            .atimensec = in.atimensec,
                            .mtime = in.mtime,
                            .mtimensec = in.mtimensec,
                            .ctime = in.ctime,
                            .ctimensec = in.ctimensec};
  if ((in.valid & FATTR_FH) != 0) request.fh = in.fh;
  return RequestBody(request);
}

absl::StatusOr<RequestBody> DecodeTmpfile(ArgReader &reader) {
  ASSIGN_OR_RETURN(auto in, reader.Struct<fuse_create_in>());
  // The kernel sends the new file's dentry name too
  // (fs/fuse/dir.c:fuse_create_open, Linux v7.3-rc7 and v6.12), which means
  // nothing for a file with no name; libfuse ignores it.
  // Pinned: KernelFactsFuseRequestsTest.TheRequestsOnNamesAreDecodedAsSent
  RETURN_IF_ERROR(reader.Name().status());
  return Ended(
      reader,
      TmpfileRequest{.flags = in.flags, .mode = in.mode, .umask = in.umask});
}

absl::StatusOr<RequestBody> DecodeRename(ArgReader &reader, uint64_t newdir,
                                         uint32_t flags) {
  ASSIGN_OR_RETURN(std::string_view oldname, reader.Name());
  ASSIGN_OR_RETURN(std::string_view newname, reader.Name());
  return Ended(reader, RenameRequest{.newdir = newdir,
                                     .flags = flags,
                                     .oldname = oldname,
                                     .newname = newname});
}

absl::StatusOr<RequestBody> DecodeRelease(ArgReader &reader) {
  ASSIGN_OR_RETURN(auto in, reader.LastStruct<fuse_release_in>());
  return RequestBody(ReleaseRequest{
      .fh = in.fh,
      .flags = in.flags,
      .flush = (in.release_flags & FUSE_RELEASE_FLUSH) != 0,
      .flock_unlock = (in.release_flags & FUSE_RELEASE_FLOCK_UNLOCK) != 0,
      .lock_owner = in.lock_owner});
}

absl::StatusOr<RequestBody> DecodeCopyFileRange(ArgReader &reader,
                                                CopyWidth width) {
  ASSIGN_OR_RETURN(auto in, reader.LastStruct<fuse_copy_file_range_in>());
  bool wide = width == CopyWidth::kWide;
  return RequestBody(CopyFileRangeRequest{
      .fh_in = in.fh_in,
      .off_in = static_cast<int64_t>(in.off_in),
      .nodeid_out = in.nodeid_out,
      .fh_out = in.fh_out,
      .off_out = static_cast<int64_t>(in.off_out),
      .length = wide ? in.len : std::min(in.len, kNarrowCopyLimit),
      .flags = in.flags,
      .width = width});
}

absl::StatusOr<RequestBody> DecodeSetxattr(ArgReader &reader) {
  ASSIGN_OR_RETURN(
      auto in, reader.Prefix<fuse_setxattr_in>(FUSE_COMPAT_SETXATTR_IN_SIZE));
  ASSIGN_OR_RETURN(std::string_view name, reader.Name());
  ASSIGN_OR_RETURN(std::span<const char> value, reader.Data(in.size));
  return RequestBody(
      SetxattrRequest{.name = name, .value = value, .flags = in.flags});
}

absl::StatusOr<RequestBody> DecodeWrite(ArgReader &reader) {
  ASSIGN_OR_RETURN(auto in, reader.Struct<fuse_write_in>());
  ASSIGN_OR_RETURN(std::span<const char> data, reader.Data(in.size));
  return RequestBody(
      WriteRequest{.fh = in.fh,
                   .offset = in.offset,
                   .data = data,
                   .flags = in.flags,
                   .cache = (in.write_flags & FUSE_WRITE_CACHE) != 0});
}

absl::StatusOr<RequestBody> DecodeIoctl(ArgReader &reader) {
  ASSIGN_OR_RETURN(auto in, reader.Struct<fuse_ioctl_in>());
  ASSIGN_OR_RETURN(std::span<const char> data, reader.Data(in.in_size));
  return RequestBody(FuseIoctlRequest{.fh = in.fh,
                                      .flags = in.flags,
                                      .cmd = in.cmd,
                                      .arg = in.arg,
                                      .in = data,
                                      .out_size = in.out_size});
}

// One opcode's arguments, as fs/fuse of Linux v7.3-rc7 and v6.12 sends
// them: the opcode header (none for the opcodes that take a name or
// nothing), then the names, each with its NUL, or the data. What follows
// the last argument of a request that ends with its opcode header, or has
// no arguments, is a later kernel's growth of it and ignored
// (ArgReader::LastStruct); after a name or data, bytes are refused.
absl::StatusOr<RequestBody> DecodeBody(ArgReader &reader, uint32_t opcode) {
  switch (opcode) {
    case FUSE_INIT:
      return DecodeInit(reader);
    case FUSE_DESTROY:
      return RequestBody(DestroyRequest{});
    case FUSE_FORGET: {
      ASSIGN_OR_RETURN(auto in, reader.LastStruct<fuse_forget_in>());
      return RequestBody(ForgetRequest{.nlookup = in.nlookup});
    }
    case FUSE_BATCH_FORGET:
      return DecodeBatchForget(reader, opcode);
    case FUSE_INTERRUPT: {
      ASSIGN_OR_RETURN(auto in, reader.LastStruct<fuse_interrupt_in>());
      return RequestBody(InterruptRequest{.target = in.unique});
    }
    case FUSE_GETATTR: {
      ASSIGN_OR_RETURN(auto in, reader.LastStruct<fuse_getattr_in>());
      GetattrRequest request;
      if ((in.getattr_flags & FUSE_GETATTR_FH) != 0) request.fh = in.fh;
      return RequestBody(request);
    }
    case FUSE_SETATTR:
      return DecodeSetattr(reader);
    case FUSE_READLINK:
      return RequestBody(ReadlinkRequest{});
    case FUSE_STATFS:
      return RequestBody(StatfsRequest{});
    case FUSE_ACCESS: {
      ASSIGN_OR_RETURN(auto in, reader.LastStruct<fuse_access_in>());
      return RequestBody(AccessRequest{.mask = in.mask});
    }
    case FUSE_LOOKUP: {
      ASSIGN_OR_RETURN(std::string_view name, reader.Name());
      return Ended(reader, LookupRequest{.name = name});
    }
    case FUSE_UNLINK: {
      ASSIGN_OR_RETURN(std::string_view name, reader.Name());
      return Ended(reader, UnlinkRequest{.name = name});
    }
    case FUSE_RMDIR: {
      ASSIGN_OR_RETURN(std::string_view name, reader.Name());
      return Ended(reader, RmdirRequest{.name = name});
    }
    case FUSE_SYMLINK: {
      ASSIGN_OR_RETURN(std::string_view name, reader.Name());
      ASSIGN_OR_RETURN(std::string_view target, reader.Name());
      return Ended(reader, SymlinkRequest{.name = name, .target = target});
    }
    case FUSE_MKNOD: {
      ASSIGN_OR_RETURN(auto in, reader.Struct<fuse_mknod_in>());
      ASSIGN_OR_RETURN(std::string_view name, reader.Name());
      return Ended(reader, MknodRequest{.name = name,
                                        .mode = in.mode,
                                        .rdev = in.rdev,
                                        .umask = in.umask});
    }
    case FUSE_MKDIR: {
      ASSIGN_OR_RETURN(auto in, reader.Struct<fuse_mkdir_in>());
      ASSIGN_OR_RETURN(std::string_view name, reader.Name());
      return Ended(
          reader,
          MkdirRequest{.name = name, .mode = in.mode, .umask = in.umask});
    }
    case FUSE_RENAME: {
      ASSIGN_OR_RETURN(auto in, reader.Struct<fuse_rename_in>());
      return DecodeRename(reader, in.newdir, /*flags=*/0);
    }
    case FUSE_RENAME2: {
      ASSIGN_OR_RETURN(auto in, reader.Struct<fuse_rename2_in>());
      return DecodeRename(reader, in.newdir, in.flags);
    }
    case FUSE_LINK: {
      ASSIGN_OR_RETURN(auto in, reader.Struct<fuse_link_in>());
      ASSIGN_OR_RETURN(std::string_view newname, reader.Name());
      return Ended(reader,
                   LinkRequest{.oldnodeid = in.oldnodeid, .newname = newname});
    }
    case FUSE_CREATE: {
      ASSIGN_OR_RETURN(auto in, reader.Struct<fuse_create_in>());
      ASSIGN_OR_RETURN(std::string_view name, reader.Name());
      return Ended(reader, CreateRequest{.name = name,
                                         .flags = in.flags,
                                         .mode = in.mode,
                                         .umask = in.umask});
    }
    case FUSE_TMPFILE:
      return DecodeTmpfile(reader);
    case FUSE_OPEN: {
      ASSIGN_OR_RETURN(auto in, reader.LastStruct<fuse_open_in>());
      return RequestBody(OpenRequest{.flags = in.flags});
    }
    case FUSE_OPENDIR: {
      ASSIGN_OR_RETURN(auto in, reader.LastStruct<fuse_open_in>());
      return RequestBody(OpendirRequest{.flags = in.flags});
    }
    case FUSE_READ: {
      ASSIGN_OR_RETURN(auto in, reader.LastStruct<fuse_read_in>());
      return RequestBody(ReadRequest{.fh = in.fh,
                                     .offset = in.offset,
                                     .size = in.size,
                                     .flags = in.flags});
    }
    case FUSE_READDIR: {
      ASSIGN_OR_RETURN(auto in, reader.LastStruct<fuse_read_in>());
      return RequestBody(
          ReaddirRequest{.fh = in.fh, .offset = in.offset, .size = in.size});
    }
    case FUSE_READDIRPLUS: {
      ASSIGN_OR_RETURN(auto in, reader.LastStruct<fuse_read_in>());
      return RequestBody(ReaddirplusRequest{
          .fh = in.fh, .offset = in.offset, .size = in.size});
    }
    case FUSE_WRITE:
      return DecodeWrite(reader);
    case FUSE_RELEASE:
      return DecodeRelease(reader);
    case FUSE_RELEASEDIR: {
      ASSIGN_OR_RETURN(auto in, reader.LastStruct<fuse_release_in>());
      return RequestBody(ReleasedirRequest{.fh = in.fh, .flags = in.flags});
    }
    case FUSE_FSYNC: {
      ASSIGN_OR_RETURN(auto in, reader.LastStruct<fuse_fsync_in>());
      return RequestBody(FsyncRequest{
          .fh = in.fh,
          .datasync = (in.fsync_flags & FUSE_FSYNC_FDATASYNC) != 0});
    }
    case FUSE_FSYNCDIR: {
      ASSIGN_OR_RETURN(auto in, reader.LastStruct<fuse_fsync_in>());
      return RequestBody(FsyncdirRequest{
          .fh = in.fh,
          .datasync = (in.fsync_flags & FUSE_FSYNC_FDATASYNC) != 0});
    }
    case FUSE_FLUSH: {
      ASSIGN_OR_RETURN(auto in, reader.LastStruct<fuse_flush_in>());
      return RequestBody(
          FlushRequest{.fh = in.fh, .lock_owner = in.lock_owner});
    }
    case FUSE_IOCTL:
      return DecodeIoctl(reader);
    case FUSE_FALLOCATE: {
      ASSIGN_OR_RETURN(auto in, reader.LastStruct<fuse_fallocate_in>());
      return RequestBody(FallocateRequest{.fh = in.fh,
                                          .offset = in.offset,
                                          .length = in.length,
                                          .mode = in.mode});
    }
    case FUSE_LSEEK: {
      ASSIGN_OR_RETURN(auto in, reader.LastStruct<fuse_lseek_in>());
      return RequestBody(LseekRequest{.fh = in.fh,
                                      .offset = static_cast<int64_t>(in.offset),
                                      .whence = in.whence});
    }
    case FUSE_COPY_FILE_RANGE:
      return DecodeCopyFileRange(reader, CopyWidth::kNarrow);
    case FUSE_COPY_FILE_RANGE_64:
      return DecodeCopyFileRange(reader, CopyWidth::kWide);
    case FUSE_SETXATTR:
      return DecodeSetxattr(reader);
    case FUSE_GETXATTR: {
      ASSIGN_OR_RETURN(auto in, reader.Struct<fuse_getxattr_in>());
      ASSIGN_OR_RETURN(std::string_view name, reader.Name());
      return Ended(reader, GetxattrRequest{.name = name, .size = in.size});
    }
    case FUSE_LISTXATTR: {
      ASSIGN_OR_RETURN(auto in, reader.LastStruct<fuse_getxattr_in>());
      return RequestBody(ListxattrRequest{.size = in.size});
    }
    case FUSE_REMOVEXATTR: {
      ASSIGN_OR_RETURN(std::string_view name, reader.Name());
      return Ended(reader, RemovexattrRequest{.name = name});
    }
    default:
      // The opcodes of the header's UnsupportedRequest: the dispatcher
      // answers ENOSYS without reading their arguments, as libfuse does.
      return RequestBody(UnsupportedRequest{});
  }
}

}  // namespace

WireTimeout ToWireTimeout(absl::Duration timeout) {
  if (timeout < absl::ZeroDuration()) return {};
  if (timeout == absl::InfiniteDuration()) {
    return {.seconds = std::numeric_limits<uint64_t>::max(),
            .nanoseconds = kLargestNanoseconds};
  }
  absl::Duration remainder;
  int64_t seconds = absl::IDivDuration(timeout, absl::Seconds(1), &remainder);
  return {.seconds = static_cast<uint64_t>(seconds),
          .nanoseconds =
              static_cast<uint32_t>(absl::ToInt64Nanoseconds(remainder))};
}

absl::StatusOr<ReplyError> ReplyError::FromErrno(int errnum) {
  std::optional<ReplyError> error = IfError(errnum);
  if (!error.has_value()) {
    return InvalidArgumentErrorBuilder()
           << "errno 0 is a success, which is EncodeReplyHeader(unique, 0)";
  }
  return *error;
}

std::optional<ReplyError> ReplyError::IfError(int errnum) {
  if (errnum == 0) return std::nullopt;
  if (errnum < 0 || errnum > kLargest) return ReplyError(ERANGE);
  if (errnum == ENOSYS) return ReplyError(EOPNOTSUPP);
  return ReplyError(errnum);
}

WireBytes<kFuseOutHeaderSize> EncodeReplyHeader(uint64_t unique,
                                                uint32_t body_size) {
  fuse_out_header out = {};
  out.len = sizeof(out) + body_size;
  out.unique = unique;
  return Bytes<kFuseOutHeaderSize>(out);
}

WireBytes<kFuseOutHeaderSize> EncodeErrorReply(uint64_t unique,
                                               ReplyError error) {
  fuse_out_header out = {};
  out.len = sizeof(out);
  out.error = -error.errnum();
  out.unique = unique;
  return Bytes<kFuseOutHeaderSize>(out);
}

WireBytes<kFuseEntryOutSize> EncodeEntry(const EntryReply &entry) {
  return Bytes<kFuseEntryOutSize>(ToEntryOut(entry));
}

WireBytes<kFuseAttrOutSize> EncodeAttr(const struct stat &attr,
                                       absl::Duration attr_timeout) {
  fuse_attr_out out = {};
  WireTimeout valid = ToWireTimeout(attr_timeout);
  out.attr_valid = valid.seconds;
  out.attr_valid_nsec = valid.nanoseconds;
  out.attr = ToFuseAttr(attr);
  return Bytes<kFuseAttrOutSize>(out);
}

WireBytes<kFuseOpenOutSize> EncodeOpen(const OpenReply &open) {
  return Bytes<kFuseOpenOutSize>(ToOpenOut(open));
}

WireBytes<kFuseCreateOutSize> EncodeCreate(const EntryReply &entry,
                                           const OpenReply &open) {
  WireBytes<kFuseCreateOutSize> out;
  StoreWire(out, ToEntryOut(entry));
  StoreWire(std::span(out).subspan(kFuseEntryOutSize), ToOpenOut(open));
  return out;
}

WireBytes<kFuseEightByteOutSize> EncodeWritten(uint32_t size) {
  fuse_write_out out = {};
  out.size = size;
  return Bytes<kFuseEightByteOutSize>(out);
}

WireBytes<kFuseEightByteOutSize> EncodeCopied(CopyWidth width, uint64_t bytes) {
  if (width == CopyWidth::kWide) {
    fuse_copy_file_range_out out = {};
    out.bytes_copied = bytes;
    return Bytes<kFuseEightByteOutSize>(out);
  }
  // A narrow copy asked for at most kNarrowCopyLimit bytes, so `bytes` fits.
  return EncodeWritten(static_cast<uint32_t>(bytes));
}

WireBytes<kFuseEightByteOutSize> EncodeLseek(int64_t offset) {
  fuse_lseek_out out = {};
  out.offset = static_cast<uint64_t>(offset);
  return Bytes<kFuseEightByteOutSize>(out);
}

WireBytes<kFuseEightByteOutSize> EncodeXattrSize(uint32_t size) {
  fuse_getxattr_out out = {};
  out.size = size;
  return Bytes<kFuseEightByteOutSize>(out);
}

// convert_statfs of libfuse (lib/fuse_lowlevel.c, libfuse 3.18.2).
WireBytes<kFuseStatfsOutSize> EncodeStatfs(const struct statvfs &stats) {
  fuse_statfs_out out = {};
  out.st.bsize = static_cast<uint32_t>(stats.f_bsize);
  out.st.frsize = static_cast<uint32_t>(stats.f_frsize);
  out.st.blocks = stats.f_blocks;
  out.st.bfree = stats.f_bfree;
  out.st.bavail = stats.f_bavail;
  out.st.files = stats.f_files;
  out.st.ffree = stats.f_ffree;
  out.st.namelen = static_cast<uint32_t>(stats.f_namemax);
  return Bytes<kFuseStatfsOutSize>(out);
}

std::string EncodeIoctl(int32_t result, std::string_view out) {
  fuse_ioctl_out header = {};
  header.result = result;
  WireBytes<kFuseIoctlOutSize> bytes = Bytes<kFuseIoctlOutSize>(header);
  return absl::StrCat(std::string_view(bytes.data(), bytes.size()), out);
}

WireBytes<kFuseInvalInodeSize> EncodeInvalInode(uint64_t nodeid, int64_t offset,
                                                int64_t length) {
  fuse_out_header header = {};
  header.len = kFuseInvalInodeSize;
  // A notification is a reply with unique 0 whose error is its code
  // (fs/fuse/dev.c:fuse_dev_do_write, Linux v7.3-rc7).
  // Pinned: FuseInvalInodeFactsTest.ANegativeOffsetDropsTheAttributesAlone
  header.error = FUSE_NOTIFY_INVAL_INODE;
  fuse_notify_inval_inode_out body = {};
  body.ino = nodeid;
  body.off = offset;
  body.len = length;
  WireBytes<kFuseInvalInodeSize> out;
  StoreWire(out, header);
  StoreWire(std::span(out).subspan(kFuseOutHeaderSize), body);
  return out;
}

bool DirentWriter::Add(std::string_view name, uint64_t ino, mode_t mode,
                       uint64_t next_offset) {
  size_t size = Size(name.size());
  if (size > buffer_.size() - used_) return false;
  std::span<char> out = buffer_.subspan(used_, size);
  fuse_dirent dirent = {};
  dirent.ino = ino;
  dirent.off = next_offset;
  dirent.namelen = static_cast<uint32_t>(name.size());
  dirent.type = DirentType(mode);
  static_assert(sizeof(dirent) == kDirentHeaderSize);
  // The padding, all of it in the record's last word (Size rounds up to one):
  // zeroed first, for the header and the name to go over.
  Store(out.last(sizeof(uint64_t)), uint64_t{0});
  StoreWire(out, dirent);
  absl::c_copy(name, out.subspan(kDirentHeaderSize).begin());
  used_ += size;
  return true;
}

bool DirentWriter::AddPlus(std::string_view name, const EntryReply &entry,
                           uint64_t next_offset) {
  size_t size = PlusSize(name.size());
  if (size > buffer_.size() - used_) return false;
  StoreWire(buffer_.subspan(used_), ToEntryOut(entry));
  // The fuse_dirent after the entry, written by Add into exactly its room.
  DirentWriter dirent(
      buffer_.subspan(used_ + kFuseEntryOutSize, size - kFuseEntryOutSize));
  dirent.Add(name, entry.attr.st_ino, entry.attr.st_mode, next_offset);
  used_ += size;
  return true;
}

bool InitGrants::Grant(InitFlag flag) {
  uint64_t bit = static_cast<uint64_t>(flag);
  // Without a branch: the proof of the reply follows both ways of one for each
  // flag (tools/parser_proof/proof_only/harness_init.cc).
  granted_ |= offered_ & bit;
  return (offered_ & bit) != 0;
}

WireBytes<kFuseInitOutSize> EncodeInit(const InitGrants &grants,
                                       const InitLimits &limits) {
  fuse_init_out out = {};
  out.major = kFuseProtocolMajor;
  out.minor = kFuseProtocolMinor;
  out.max_readahead = limits.max_readahead;
  out.flags = static_cast<uint32_t>(grants.flags());
  // An upper flag is granted only if offered, and offered only with
  // FUSE_INIT_EXT, so this is 0 where libfuse leaves flags2 unset.
  out.flags2 = static_cast<uint32_t>(grants.flags() >> kFlags2Shift);
  out.max_write = limits.max_write;
  out.time_gran = limits.time_gran;
  out.max_pages = limits.max_pages;
  out.max_stack_depth = limits.max_stack_depth;
  return Bytes<kFuseInitOutSize>(out);
}

namespace {

// The fuse_in_header of `message`, if it has one whose len is its size.
absl::StatusOr<fuse_in_header> ReadInHeader(std::span<const char> message) {
  if (message.size() < sizeof(fuse_in_header)) {
    return ProducedErrnoToStatus(
        EIO, absl::StrCat("malformed FUSE message of ", message.size(),
                          " bytes, shorter than its header"));
  }
  auto in = Load<fuse_in_header>(message);
  if (in.len != message.size()) {
    return Malformed(in.opcode, absl::StrCat("len ", in.len, " of a ",
                                             message.size(), "-byte message"));
  }
  return in;
}

RequestHeader ToRequestHeader(const fuse_in_header &in) {
  return {.opcode = in.opcode,
          .unique = in.unique,
          .nodeid = in.nodeid,
          .uid = in.uid,
          .gid = in.gid,
          .pid = in.pid};
}

}  // namespace

absl::StatusOr<RequestHeader> DecodeRequestHeader(
    std::span<const char> message) {
  ASSIGN_OR_RETURN(fuse_in_header in, ReadInHeader(message));
  return ToRequestHeader(in);
}

bool AwaitsReply(uint32_t opcode) {
  return opcode != FUSE_FORGET && opcode != FUSE_BATCH_FORGET &&
         opcode != FUSE_INTERRUPT;
}

uint32_t NamedValidBits(const AttrChanges &changes) {
  return (changes.mode ? FATTR_MODE : 0) | (changes.uid ? FATTR_UID : 0) |
         (changes.gid ? FATTR_GID : 0) | (changes.size ? FATTR_SIZE : 0) |
         (changes.atime ? FATTR_ATIME : 0) | (changes.mtime ? FATTR_MTIME : 0) |
         (changes.atime_now ? FATTR_ATIME_NOW : 0) |
         (changes.mtime_now ? FATTR_MTIME_NOW : 0) |
         (changes.ctime ? FATTR_CTIME : 0) |
         (changes.kill_suidgid ? FATTR_KILL_SUIDGID : 0);
}

absl::StatusOr<DecodedRequest> DecodeDeviceMessage(
    std::span<const char> message, SessionState state) {
  ASSIGN_OR_RETURN(fuse_in_header in, ReadInHeader(message));
  if (in.total_extlen != 0) {
    return Malformed(in.opcode, "an extension, which dcfs never grants");
  }
  bool is_init = in.opcode == FUSE_INIT;
  if (state == SessionState::kAwaitingInit && !is_init) {
    return Malformed(in.opcode, "a request before INIT");
  }
  if (state == SessionState::kInitialized && is_init) {
    return Malformed(in.opcode, "a second INIT");
  }
  ArgReader reader(in.opcode, message.subspan(sizeof(in)));
  ASSIGN_OR_RETURN(RequestBody body, DecodeBody(reader, in.opcode));
  return DecodedRequest{.header = ToRequestHeader(in), .body = std::move(body)};
}

}  // namespace dcfs
