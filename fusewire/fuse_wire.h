// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The FUSE wire format: the one place that reads and writes the structs of
// the kernel's include/uapi/linux/fuse.h (protocol 7.46). Pure: no syscalls,
// no libfuse, no state (docs/plan/notes/own-fuse-protocol-2026-12-19.md,
// section 2). Structs are copied by std::memcpy, never cast from a buffer,
// so alignment never matters. The uapi names stay in fuse_wire.cc, so this
// header can be included beside another that defines them too. Decoding
// refuses, never guesses: a message whose lengths disagree with its structs is
// a ProducedErrnoToStatus EIO, which no correct kernel causes.
// Read, not pinned: fuse_layout_test compares the headers of the kernels.
#ifndef FUSEWIRE_FUSE_WIRE_H_
#define FUSEWIRE_FUSE_WIRE_H_

#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/time/time.h"

namespace dcfs {

// The protocol version dcfs speaks: the one INIT replies name, and the one
// whose struct sizes the decoder requires (the kernel sizes what it sends by
// the minor the reply names: fs/fuse/inode.c:process_init_reply, Linux
// v7.3-rc7). fuse_wire.cc checks that //third_party/linux_uapi's header is
// exactly this version, so a new pin is a deliberate edit here too.
// Pinned: KernelFactsFuseRequestsTest.TheRequestsOfAFileAreDecodedAsSent
inline constexpr uint32_t kFuseProtocolMajor = 7;
inline constexpr uint32_t kFuseProtocolMinor = 46;

// The sizes of the wire structs this header's encoders return, each checked
// against the uapi struct's sizeof in fuse_wire.cc.
inline constexpr size_t kFuseInHeaderSize = 40;   // fuse_in_header
inline constexpr size_t kFuseOutHeaderSize = 16;  // fuse_out_header
inline constexpr size_t kFuseEntryOutSize = 128;  // fuse_entry_out
inline constexpr size_t kFuseAttrOutSize = 104;   // fuse_attr_out
inline constexpr size_t kFuseOpenOutSize = 16;    // fuse_open_out
// CREATE's and TMPFILE's reply: fuse_entry_out, then fuse_open_out.
inline constexpr size_t kFuseCreateOutSize =
    kFuseEntryOutSize + kFuseOpenOutSize;
// fuse_write_out, fuse_copy_file_range_out, fuse_lseek_out and
// fuse_getxattr_out are 8 bytes each.
inline constexpr size_t kFuseEightByteOutSize = 8;
inline constexpr size_t kFuseStatfsOutSize = 80;  // fuse_statfs_out
inline constexpr size_t kFuseIoctlOutSize = 16;   // fuse_ioctl_out
inline constexpr size_t kFuseInitOutSize = 64;    // fuse_init_out
inline constexpr size_t kFuseWriteInSize = 40;    // fuse_write_in
// FUSE_NOTIFY_INVAL_INODE: fuse_out_header, then
// fuse_notify_inval_inode_out.
inline constexpr size_t kFuseInvalInodeSize = kFuseOutHeaderSize + 24;

template <size_t kSize>
using WireBytes = std::array<char, kSize>;

// A timeout as entry_valid and entry_valid_nsec (or attr_valid and
// attr_valid_nsec) carry it.
struct WireTimeout {
  uint64_t seconds = 0;
  uint32_t nanoseconds = 0;

  friend bool operator==(const WireTimeout &, const WireTimeout &) = default;
};

// `timeout` exactly: whole seconds and the remainder in nanoseconds. A
// negative timeout is zero and an infinite one is UINT64_MAX seconds and
// 999999999 nanoseconds, as libfuse sends them
// (lib/fuse_lowlevel.c:calc_timeout_sec and calc_timeout_nsec, libfuse
// 3.18.2, from absl::ToDoubleSeconds of the duration); the kernel reads that
// as never expiring (test/qemu/guest/kernel_facts_test.cc, kLongestSeconds).
// libfuse's double loses nanoseconds on some finite values; this does not.
WireTimeout ToWireTimeout(absl::Duration timeout);

// The error of a reply. An errno outside [1, 511] becomes ERANGE, as libfuse
// sent it (lib/fuse_lowlevel.c:fuse_send_reply_iov_nofree, libfuse 3.18.2): the
// kernel's write of another is EINVAL (fs/fuse/dev.c:fuse_dev_do_write, Linux
// v7.3-rc7 and v6.12). Zero is no error: a success is EncodeReplyHeader(unique,
// 0), so FromErrno refuses it (InvalidArgument). ENOSYS becomes EOPNOTSUPP: at
// an ENOSYS the kernel stops asking for the op, and FSYNC and FLUSH then
// succeed without dcfs (docs/design.md, "Errors the kernel remembers").
// Pinned: FuseReplyFactsTest.AnErrorOutOfRangeLeavesTheRequestWaiting
// Pinned: FuseEnosysFactsTest.AnOpAnsweredEnosysIsAskedForNoMore
class ReplyError {
 public:
  // The largest error the kernel takes in a reply (fs/fuse/dev.c:
  // fuse_dev_do_write refuses -512 and below, Linux v7.3-rc7 and v6.12).
  // Pinned: FuseReplyFactsTest.AnErrorOutOfRangeLeavesTheRequestWaiting
  static constexpr int kLargest = 511;

  static absl::StatusOr<ReplyError> FromErrno(int errnum);
  // FromErrno with no refusal: the error of `errnum`, or none for 0. An errno
  // known only at run time has no other way into a reply.
  static std::optional<ReplyError> IfError(int errnum);
  // `kErrnum`, which the compiler holds in [1, kLargest]: a constant reply
  // error, with no refusal for its caller to handle. Of<ENOSYS>() is for the
  // opcodes that dcfs does not serve.
  template <int kErrnum>
    requires(kErrnum >= 1 && kErrnum <= kLargest)
  static constexpr ReplyError Of() {
    return ReplyError(kErrnum);
  }
  constexpr int errnum() const { return errnum_; }

 private:
  constexpr explicit ReplyError(int errnum) : errnum_(errnum) {}
  int errnum_;
};

// The header of a successful reply to `unique` with a body of `body_size`
// bytes.
WireBytes<kFuseOutHeaderSize> EncodeReplyHeader(uint64_t unique,
                                                uint32_t body_size);
// The whole of an error reply to `unique`: a header and no body (the kernel
// refuses an error reply with a body: fs/fuse/dev.c:fuse_dev_do_write, Linux
// v7.3-rc7).
// Pinned: FuseReplyFactsTest.AWrongBodyEndsTheRequestWithEio
WireBytes<kFuseOutHeaderSize> EncodeErrorReply(uint64_t unique,
                                               ReplyError error);

// An entry: LOOKUP's, MKNOD's, MKDIR's, SYMLINK's and LINK's reply, and
// half of CREATE's. A negative entry (the name does not exist, kept by the
// kernel for `entry_timeout`) has node id 0 and zeroed attributes.
struct EntryReply {
  uint64_t nodeid = 0;
  uint64_t generation = 0;
  struct stat attr = {};
  absl::Duration entry_timeout;
  absl::Duration attr_timeout;
};

WireBytes<kFuseEntryOutSize> EncodeEntry(const EntryReply &entry);
// GETATTR's and SETATTR's reply.
WireBytes<kFuseAttrOutSize> EncodeAttr(const struct stat &attr,
                                       absl::Duration attr_timeout);

// OPEN's and OPENDIR's reply, and half of CREATE's. dcfs sets none of
// libfuse's other open flags (direct_io, keep_cache and the rest are never
// set in dcfs/dir_cache_fs.cc), so only passthrough is carried.
struct OpenReply {
  uint64_t fh = 0;
  // The id FUSE_DEV_IOC_BACKING_OPEN returned, which makes the open a
  // passthrough one (FOPEN_PASSTHROUGH); none for a declined open.
  std::optional<int32_t> backing_id;
};

WireBytes<kFuseOpenOutSize> EncodeOpen(const OpenReply &open);
WireBytes<kFuseCreateOutSize> EncodeCreate(const EntryReply &entry,
                                           const OpenReply &open);
// WRITE's reply: the bytes written.
WireBytes<kFuseEightByteOutSize> EncodeWritten(uint32_t size);

// Which reply a copy needs: COPY_FILE_RANGE's 32-bit fuse_write_out, or
// COPY_FILE_RANGE_64's fuse_copy_file_range_out (Linux 6.18, protocol 7.45).
enum class CopyWidth { kNarrow, kWide };

// A copy's reply: `bytes` copied, as `width` carries it. A narrow copy is
// never asked for more than kNarrowCopyLimit (the decoder clamps it), so its
// count fits.
WireBytes<kFuseEightByteOutSize> EncodeCopied(CopyWidth width, uint64_t bytes);
WireBytes<kFuseEightByteOutSize> EncodeLseek(int64_t offset);
// GETXATTR's and LISTXATTR's reply to a size query (size 0): the size the
// value or the list needs.
WireBytes<kFuseEightByteOutSize> EncodeXattrSize(uint32_t size);
WireBytes<kFuseStatfsOutSize> EncodeStatfs(const struct statvfs &stats);
// IOCTL's reply: fuse_ioctl_out with `result` (0, or a negative errno the
// caller's ioctl returns: fs/fuse/ioctl.c:fuse_do_ioctl, Linux v7.3-rc7),
// then `out`, the bytes copied back to the caller.
// Pinned: FuseReplyFactsTest.AnIoctlsErrorComesWithItsBytes
std::string EncodeIoctl(int32_t result, std::string_view out);

// FUSE_NOTIFY_INVAL_INODE for `nodeid`: drops the kernel's cached data of
// [offset, offset + length), or its attributes alone for a negative offset
// (fs/fuse/inode.c:fuse_reverse_inval_inode, Linux v7.3-rc7). The whole
// message, written to the device as a reply is.
// Pinned: FuseInvalInodeFactsTest.ANegativeOffsetDropsTheAttributesAlone
WireBytes<kFuseInvalInodeSize> EncodeInvalInode(uint64_t nodeid, int64_t offset,
                                                int64_t length);

// READDIR's and READDIRPLUS's reply: entries appended to `buffer` (the
// request's size) while they fit, each a fuse_dirent (or a fuse_direntplus)
// and its name, zero-padded to 8 bytes, as fuse_add_direntry and
// fuse_add_direntry_plus write them (lib/fuse_lowlevel.c, libfuse 3.18.2).
class DirentWriter {
 public:
  explicit DirentWriter(std::span<char> buffer) : buffer_(buffer) {}

  // The bytes an entry named by `name_size` bytes takes, padding included.
  static constexpr size_t Size(size_t name_size) {
    return Align(kDirentHeaderSize + name_size);
  }
  static constexpr size_t PlusSize(size_t name_size) {
    return Align(kDirentPlusHeaderSize + name_size);
  }

  // Appends an entry of an object with inode number `ino` and mode `mode`
  // (its type bits are what the entry carries), whose next entry is at
  // `next_offset`. False, with nothing written, if it does not fit.
  bool Add(std::string_view name, uint64_t ino, mode_t mode,
           uint64_t next_offset);
  // As Add, for READDIRPLUS: `entry` is the object's entry, and its
  // attributes give the inode number and type.
  bool AddPlus(std::string_view name, const EntryReply &entry,
               uint64_t next_offset);

  // The bytes written so far: the reply's body is the buffer's first size().
  size_t size() const { return used_; }

 private:
  // offsetof(fuse_dirent, name) and the size of fuse_direntplus before its
  // name (FUSE_NAME_OFFSET, FUSE_NAME_OFFSET_DIRENTPLUS); checked in
  // fuse_wire.cc.
  static constexpr size_t kDirentHeaderSize = 24;
  static constexpr size_t kDirentPlusHeaderSize =
      kFuseEntryOutSize + kDirentHeaderSize;
  // FUSE_DIRENT_ALIGN.
  static constexpr size_t Align(size_t size) {
    return (size + sizeof(uint64_t) - 1) & ~(sizeof(uint64_t) - 1);
  }

  std::span<char> buffer_;
  size_t used_ = 0;
};

// The INIT flags dcfs grants: what libfuse grants today for dcfs's settings
// (the note's section 1.3). Their values are the kernel's FUSE_* bits
// (flags2 as the upper 32), checked in fuse_wire.cc.
enum class InitFlag : uint64_t {
  kAsyncRead = uint64_t{1} << 0,
  kExportSupport = uint64_t{1} << 4,
  kBigWrites = uint64_t{1} << 5,
  kDontMask = uint64_t{1} << 6,
  kAutoInvalData = uint64_t{1} << 12,
  kDoReaddirplus = uint64_t{1} << 13,
  kReaddirplusAuto = uint64_t{1} << 14,
  kAsyncDio = uint64_t{1} << 15,
  kPosixAcl = uint64_t{1} << 20,
  kMaxPages = uint64_t{1} << 22,
  kCacheSymlinks = uint64_t{1} << 23,
  kHandleKillprivV2 = uint64_t{1} << 28,
  kInitExt = uint64_t{1} << 30,
  kPassthrough = uint64_t{1} << 37,
};

// What the kernel's INIT offers, decoded once.
struct InitOffer {
  uint32_t major = 0;
  uint32_t minor = 0;
  uint32_t max_readahead = 0;
  // flags, and flags2 as the upper 32 bits when FUSE_INIT_EXT is offered,
  // as libfuse joins them (lib/fuse_lowlevel.c:_do_init, libfuse 3.18.2).
  uint64_t flags = 0;
};

// The flags an INIT reply grants: only ever offered ones, which is
// libfuse's rule (fuse_set_feature_flag, and _do_init's want_flags_valid).
class InitGrants {
 public:
  explicit InitGrants(const InitOffer &offer) : offered_(offer.flags) {}

  // Grants `flag` if the offer has it, and says whether it did.
  bool Grant(InitFlag flag);
  uint64_t flags() const { return granted_; }

 private:
  uint64_t offered_;
  uint64_t granted_ = 0;
};

// The numbers of an INIT reply. max_background and congestion_threshold are
// always 0, as libfuse sends them for dcfs (the kernel then keeps its own:
// fs/fuse/inode.c:process_init_limits, Linux v7.3-rc7), and so is
// request_timeout (a kernel abort on a timer: docs/rules/style/no-timers.md).
// Pinned: FuseReplyFactsTest.ALimitOfZeroLeavesTheKernelItsOwn
struct InitLimits {
  uint32_t max_readahead = 0;
  uint32_t max_write = 0;
  uint16_t max_pages = 0;
  uint32_t time_gran = 0;
  // Nonzero only with kPassthrough granted.
  uint32_t max_stack_depth = 0;
};

// INIT's reply body, with the protocol version of //third_party/linux_uapi
// (7.46) and flags2 the upper 32 bits of the grants.
WireBytes<kFuseInitOutSize> EncodeInit(const InitGrants &grants,
                                       const InitLimits &limits);

// A request's header (fuse_in_header). For an INTERRUPT, `unique` has
// FUSE_INT_REQ_BIT set (fs/fuse/dev.c:fuse_read_interrupt, Linux v7.3-rc7).
// Pinned: KernelFactsFuseInterruptTest.ASignalQueuesAnInterruptOfTheRequest
struct RequestHeader {
  uint32_t opcode = 0;
  uint64_t unique = 0;
  uint64_t nodeid = 0;
  uint32_t uid = 0;
  uint32_t gid = 0;
  uint32_t pid = 0;
};

// The requests, one struct per opcode, with what the opcode header and the
// payload carry; the node id is the header's. Names and data point into the
// decoded message's bytes, which must outlive them.
struct InitRequest {
  InitOffer offer;
};
struct DestroyRequest {};
struct LookupRequest {
  std::string_view name;
};
struct ForgetRequest {
  uint64_t nlookup = 0;
};
struct ForgetOne {
  uint64_t nodeid = 0;
  uint64_t nlookup = 0;
};
struct BatchForgetRequest {
  std::vector<ForgetOne> forgets;
};
struct GetattrRequest {
  // Under FUSE_GETATTR_FH: the handle of the open file stat'ed.
  std::optional<uint64_t> fh;
};
// The attributes a SETATTR changes: the kernel's FATTR_* bits that libfuse
// passes on (lib/fuse_lowlevel.c:_do_setattr, libfuse 3.18.2), and one flag
// for any other bit. FATTR_FH is SetattrRequest::fh, and FATTR_LOCKOWNER is
// dropped, as libfuse drops it.
struct AttrChanges {
  bool mode = false;
  bool uid = false;
  bool gid = false;
  bool size = false;
  bool atime = false;
  bool mtime = false;
  bool atime_now = false;
  bool mtime_now = false;
  bool ctime = false;
  bool kill_suidgid = false;
  // A valid bit set that none of the above names, nor FATTR_FH or
  // FATTR_LOCKOWNER: libfuse's FUSE_SET_ATTR_KILL_SGID (bit 12), which it
  // passes on, and any bit above FATTR_KILL_SUIDGID (bit 11), which it masks
  // off; no kernel sends one today (include/uapi/linux/fuse.h, Linux
  // v7.3-rc7). It changes nothing dcfs makes, yet the request is not one
  // that sets nothing: no chown(-1, -1) runs for it (dcfs::SetsNothing).
  // Read, not pinned: a new bit would be ignored, as said here.
  bool unnamed_bits = false;
};
struct SetattrRequest {
  AttrChanges changes;
  std::optional<uint64_t> fh;
  uint32_t mode = 0;
  uint32_t uid = 0;
  uint32_t gid = 0;
  uint64_t size = 0;
  uint64_t atime = 0;
  uint32_t atimensec = 0;
  uint64_t mtime = 0;
  uint32_t mtimensec = 0;
  uint64_t ctime = 0;
  uint32_t ctimensec = 0;
};
struct ReadlinkRequest {};
struct SymlinkRequest {
  std::string_view name;
  std::string_view target;
};
struct MknodRequest {
  std::string_view name;
  uint32_t mode = 0;
  uint32_t rdev = 0;
  uint32_t umask = 0;
};
struct MkdirRequest {
  std::string_view name;
  uint32_t mode = 0;
  uint32_t umask = 0;
};
struct UnlinkRequest {
  std::string_view name;
};
struct RmdirRequest {
  std::string_view name;
};
// RENAME (flags 0) and RENAME2.
struct RenameRequest {
  uint64_t newdir = 0;
  uint32_t flags = 0;
  std::string_view oldname;
  std::string_view newname;
};
// The header's node id is the new parent.
struct LinkRequest {
  uint64_t oldnodeid = 0;
  std::string_view newname;
};
struct OpenRequest {
  uint32_t flags = 0;
};
struct OpendirRequest {
  uint32_t flags = 0;
};
struct ReadRequest {
  uint64_t fh = 0;
  uint64_t offset = 0;
  uint32_t size = 0;
  // The file's open flags at the time of the read.
  uint32_t flags = 0;
};
struct ReaddirRequest {
  uint64_t fh = 0;
  uint64_t offset = 0;
  uint32_t size = 0;
};
struct ReaddirplusRequest {
  uint64_t fh = 0;
  uint64_t offset = 0;
  uint32_t size = 0;
};
struct WriteRequest {
  uint64_t fh = 0;
  uint64_t offset = 0;
  std::span<const char> data;
  // The file's open flags at the time of the write (dcfs's declined path
  // reads them: DirCacheFS's FileIoOf).
  uint32_t flags = 0;
  // FUSE_WRITE_CACHE: a writeback of the page cache, libfuse's writepage.
  bool cache = false;
};
struct StatfsRequest {};
struct ReleaseRequest {
  uint64_t fh = 0;
  uint32_t flags = 0;
  bool flush = false;         // FUSE_RELEASE_FLUSH
  bool flock_unlock = false;  // FUSE_RELEASE_FLOCK_UNLOCK
  uint64_t lock_owner = 0;
};
struct ReleasedirRequest {
  uint64_t fh = 0;
  uint32_t flags = 0;
};
struct FsyncRequest {
  uint64_t fh = 0;
  bool datasync = false;  // FUSE_FSYNC_FDATASYNC
};
struct FsyncdirRequest {
  uint64_t fh = 0;
  bool datasync = false;
};
// The opcode header is fuse_setxattr_in's first 8 bytes
// (FUSE_COMPAT_SETXATTR_IN_SIZE): dcfs never grants FUSE_SETXATTR_EXT,
// which would add setxattr_flags.
struct SetxattrRequest {
  std::string_view name;
  std::span<const char> value;
  uint32_t flags = 0;
};
struct GetxattrRequest {
  std::string_view name;
  uint32_t size = 0;
};
struct ListxattrRequest {
  uint32_t size = 0;
};
struct RemovexattrRequest {
  std::string_view name;
};
struct FlushRequest {
  uint64_t fh = 0;
  uint64_t lock_owner = 0;
};
struct AccessRequest {
  uint32_t mask = 0;
};
struct CreateRequest {
  std::string_view name;
  uint32_t flags = 0;
  uint32_t mode = 0;
  uint32_t umask = 0;
};
struct TmpfileRequest {
  uint32_t flags = 0;
  uint32_t mode = 0;
  uint32_t umask = 0;
};
// The unique of the request the caller interrupted.
struct InterruptRequest {
  uint64_t target = 0;
};
struct FuseIoctlRequest {
  uint64_t fh = 0;
  uint32_t flags = 0;
  uint32_t cmd = 0;
  uint64_t arg = 0;
  std::span<const char> in;
  uint32_t out_size = 0;
};
struct FallocateRequest {
  uint64_t fh = 0;
  uint64_t offset = 0;
  uint64_t length = 0;
  uint32_t mode = 0;
};
struct LseekRequest {
  uint64_t fh = 0;
  int64_t offset = 0;
  uint32_t whence = 0;
};
// COPY_FILE_RANGE and COPY_FILE_RANGE_64. A narrow copy's `length` is
// clamped to kNarrowCopyLimit, as libfuse clamps it, since its reply's count
// is 32 bits (lib/fuse_lowlevel.c:_do_copy_file_range, libfuse 3.18.2).
inline constexpr uint64_t kNarrowCopyLimit = 0xfffff000;
struct CopyFileRangeRequest {
  uint64_t fh_in = 0;
  int64_t off_in = 0;
  uint64_t nodeid_out = 0;
  uint64_t fh_out = 0;
  int64_t off_out = 0;
  uint64_t length = 0;
  uint64_t flags = 0;
  CopyWidth width = CopyWidth::kNarrow;
};
// An opcode dcfs answers ENOSYS (the note's section 1.2: locks, BMAP, POLL,
// STATX, SYNCFS, the DAX mappings, NOTIFY_REPLY), or one this protocol does
// not know. The header's opcode says which.
struct UnsupportedRequest {};

using RequestBody = std::variant<
    InitRequest, DestroyRequest, LookupRequest, ForgetRequest,
    BatchForgetRequest, GetattrRequest, SetattrRequest, ReadlinkRequest,
    SymlinkRequest, MknodRequest, MkdirRequest, UnlinkRequest, RmdirRequest,
    RenameRequest, LinkRequest, OpenRequest, OpendirRequest, ReadRequest,
    ReaddirRequest, ReaddirplusRequest, WriteRequest, StatfsRequest,
    ReleaseRequest, ReleasedirRequest, FsyncRequest, FsyncdirRequest,
    SetxattrRequest, GetxattrRequest, ListxattrRequest, RemovexattrRequest,
    FlushRequest, AccessRequest, CreateRequest, TmpfileRequest,
    InterruptRequest, FuseIoctlRequest, FallocateRequest, LseekRequest,
    CopyFileRangeRequest, UnsupportedRequest>;

struct DecodedRequest {
  RequestHeader header;
  RequestBody body;
};

// Whether the connection's INIT was answered: before it only INIT is
// accepted, after it INIT is not, as libfuse refuses both with EIO
// (lib/fuse_lowlevel.c:fuse_req_opcode_sanity_ok, libfuse 3.18.2).
enum class SessionState { kAwaitingInit, kInitialized };

// Decodes one message as /dev/fuse delivers it: fuse_in_header, the opcode
// header, the payload, consecutive. The result points into `message`.
// Refused with EIO (ProducedErrnoToStatus): a header's len not the size, a
// nonzero total_extlen (dcfs grants none), an opcode header cut short or,
// before a name or data, grown (with nothing after it, growth is a later
// kernel's, read by its prefix), a name without its NUL, bytes after the
// last name, a WRITE, IOCTL, SETXATTR or BATCH_FORGET whose sizes disagree
// with its payload, and an opcode `state` does not allow.
absl::StatusOr<DecodedRequest> DecodeDeviceMessage(
    std::span<const char> message, SessionState state);

// The header of `message`, as DecodeDeviceMessage decodes it, for a message
// whose body it refuses: whom the refusal answers. Refused as it refuses a
// message shorter than its header or whose header's len is not its size.
absl::StatusOr<RequestHeader> DecodeRequestHeader(
    std::span<const char> message);

// Whether the kernel waits for a reply to a request of `opcode`: not for a
// FORGET or a BATCH_FORGET (fs/fuse/dev.c:fuse_read_forget, Linux v7.3-rc7:
// no request, so nothing to answer), nor for an INTERRUPT, whose reply only
// says "again" or "never" (fs/fuse/dev.c:fuse_dev_do_write).
// Pinned: KernelFactsFuseRequestsTest.OneForgetIsAForgetAndSeveralAreABatch
// Pinned: KernelFactsFuseInterruptTest.AnEagainReplyQueuesTheInterruptAgain
// Pinned: KernelFactsFuseInterruptTest.AnEnosysAnswerEndsTheInterrupts
bool AwaitsReply(uint32_t opcode);

// The FATTR_* bits `changes` names, as libfuse 3.18.2 handed them to its
// setattr op (its to_set, lib/fuse_lowlevel.c:_do_setattr), without any
// unnamed bit: what the protocol events record of a SETATTR.
uint32_t NamedValidBits(const AttrChanges &changes);

}  // namespace dcfs

#endif  // FUSEWIRE_FUSE_WIRE_H_
