// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The FUSE wire module on its own: each request decoded from the bytes the
// kernel sends, each malformed message refused with EIO, and each reply
// encoded field by field against the kernel's structs.
#include "dcfs/fuse_wire.h"

#include <linux/fuse.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "dcfs/status.h"
#include "dcfs/testonly/fuse_wire_cases.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::Optional;

// chosen: distinct values for the fields of each struct, so that a field
// read from or written to the wrong place shows.
constexpr uint64_t kUnique = 42;
constexpr uint64_t kNode = 7;
constexpr uint32_t kUid = 1000;
constexpr uint32_t kGid = 100;
constexpr uint32_t kPid = 4321;
constexpr uint64_t kFh = 11;
constexpr uint64_t kOtherFh = 12;
constexpr uint64_t kOtherNode = 13;
constexpr uint64_t kOffset = 8192;
constexpr uint32_t kSize = 4096;
constexpr uint32_t kOpenFlags = 0100002;  // O_LARGEFILE | O_RDWR
constexpr uint32_t kMode = 0640;
constexpr uint32_t kUmask = 022;
constexpr uint32_t kRdev = 0x0801;
constexpr uint64_t kNlookup = 3;
constexpr uint64_t kOtherNlookup = 9;
constexpr uint64_t kLockOwner = 17;
constexpr uint64_t kTime = 1700000000;
constexpr uint32_t kNanoseconds = 999999999;
constexpr uint32_t kRenameFlags = 4;        // RENAME_WHITEOUT
constexpr uint32_t kAccessMask = 4;         // R_OK
constexpr uint32_t kXattrFlags = 1;         // XATTR_CREATE
constexpr uint32_t kIoctlCmd = 0x80086601;  // FS_IOC_GETFLAGS
constexpr uint64_t kIoctlArg = 0x1000;
constexpr uint32_t kIoctlOutSize = 8;
constexpr uint32_t kFallocateMode = 3;  // FALLOC_FL_KEEP_SIZE | PUNCH_HOLE
constexpr uint32_t kWhence = 3;         // SEEK_DATA
constexpr uint32_t kMaxReadahead = 131072;
constexpr uint32_t kMinor = 46;
constexpr uint64_t kGeneration = 28;
constexpr int32_t kBackingId = 31;
constexpr uint64_t kLarge = uint64_t{1} << 40;
constexpr std::string_view kData = "hello";
// Body fields that a header field of the same type must not equal, so that
// a decoder reading the header's in their place fails: a SETATTR's new
// owner and group (not the caller's kUid and kGid), a BATCH_FORGET's node
// (not the header's kNode), an INTERRUPT's target (not its own kUnique).
constexpr uint32_t kOwnerUid = 2000;
constexpr uint32_t kOwnerGid = 200;
constexpr uint64_t kForgetNode = 21;
constexpr uint64_t kTargetUnique = 44;
// COPY_FILE_RANGE's flags, unlike every other field of it.
constexpr uint64_t kCopyFlags = 5;
// The largest device numbers glibc's and the kernel's encodings agree on:
// a 12-bit major and a 20-bit minor (include/linux/kdev_t.h:new_encode_dev,
// Linux v7.3-rc7).
constexpr uint32_t kLargestMajor = (1u << 12) - 1;
constexpr uint32_t kLargestMinor = (1u << 20) - 1;
// fuse_init_in's and fuse_init_out's flags2 are the upper 32 bits.
constexpr int kFlags2Shift = 32;
// The DT_* value's place in a mode (S_IFMT >> 12), as fuse_dirent::type.
constexpr int kDirentTypeShift = 12;

// `value`'s bytes.
template <typename T>
std::string Raw(const T &value) {
  return {reinterpret_cast<const char *>(&value), sizeof(value)};
}

// A message as the kernel sends it: fuse_in_header, then `args`.
std::string Message(uint32_t opcode, std::string_view args) {
  fuse_in_header in = {};
  in.len = static_cast<uint32_t>(sizeof(in) + args.size());
  in.opcode = opcode;
  in.unique = kUnique;
  in.nodeid = kNode;
  in.uid = kUid;
  in.gid = kGid;
  in.pid = kPid;
  return Raw(in) + std::string(args);
}

// A name and its NUL.
std::string Name(std::string_view name) {
  return std::string(name) + std::string(1, '\0');
}

absl::StatusOr<DecodedRequest> Decode(
    const std::string &message,
    SessionState state = SessionState::kInitialized) {
  return DecodeDeviceMessage(std::span(message.data(), message.size()), state);
}

// A decoded request's names and data point into its message, so a temporary
// message is refused: it is destroyed before the request is read.
absl::StatusOr<DecodedRequest> Decode(
    std::string &&message,
    SessionState state = SessionState::kInitialized) = delete;

// The body of `message`, decoded after INIT, as a `T`; a test failure if
// it is refused or another request.
template <typename T>
T DecodeAs(const std::string &message) {
  absl::StatusOr<DecodedRequest> decoded = Decode(message);
  EXPECT_THAT(decoded, IsOk());
  const T *body = decoded.ok() ? std::get_if<T>(&decoded->body) : nullptr;
  EXPECT_NE(body, nullptr) << "not decoded as the request expected";
  return body == nullptr ? T{} : *body;
}

// The same for a temporary message: see Decode.
template <typename T>
T DecodeAs(std::string &&message) = delete;

// A refused message gets EIO, and the refusal is dcfs's own.
void ExpectRefused(const std::string &message,
                   SessionState state = SessionState::kInitialized) {
  absl::StatusOr<DecodedRequest> decoded = Decode(message, state);
  EXPECT_EQ(StatusToErrno(decoded.status()), EIO) << decoded.status();
  EXPECT_TRUE(ProducedByDcfs(decoded.status()));
}

std::string_view View(std::span<const char> data) {
  return {data.data(), data.size()};
}

// ---- The header and the session's state ----

TEST(FuseWireDecodeTest, TheHeaderIsDecoded) {
  std::string message = Message(FUSE_READLINK, "");
  absl::StatusOr<DecodedRequest> decoded = Decode(message);
  ASSERT_THAT(decoded, IsOk());
  EXPECT_EQ(decoded->header.opcode, FUSE_READLINK);
  EXPECT_EQ(decoded->header.unique, kUnique);
  EXPECT_EQ(decoded->header.nodeid, kNode);
  EXPECT_EQ(decoded->header.uid, kUid);
  EXPECT_EQ(decoded->header.gid, kGid);
  EXPECT_EQ(decoded->header.pid, kPid);
  EXPECT_TRUE(std::holds_alternative<ReadlinkRequest>(decoded->body));
}

// The header of a message whose body is refused still names the request,
// so that the refusal can answer it.
TEST(FuseWireDecodeTest, TheHeaderOfARefusedBodyIsDecoded) {
  std::string message = Message(FUSE_LOOKUP, "abc");
  ExpectRefused(message);
  absl::StatusOr<RequestHeader> header =
      DecodeRequestHeader(std::span(message.data(), message.size()));
  ASSERT_THAT(header, IsOk());
  EXPECT_EQ(header->opcode, FUSE_LOOKUP);
  EXPECT_EQ(header->unique, kUnique);
  EXPECT_EQ(header->nodeid, kNode);
  EXPECT_EQ(header->uid, kUid);
  EXPECT_EQ(header->gid, kGid);
  EXPECT_EQ(header->pid, kPid);
  // But not of a message whose header is refused.
  std::string short_message = message.substr(0, sizeof(fuse_in_header) - 1);
  EXPECT_EQ(StatusToErrno(DecodeRequestHeader(std::span(short_message.data(),
                                                        short_message.size()))
                              .status()),
            EIO);
  std::string longer = message + "x";
  EXPECT_EQ(
      StatusToErrno(DecodeRequestHeader(std::span(longer.data(), longer.size()))
                        .status()),
      EIO);
}

TEST(FuseWireDecodeTest, OnlyForgetsAndInterruptsAwaitNoReply) {
  for (uint32_t opcode : {uint32_t{FUSE_FORGET}, uint32_t{FUSE_BATCH_FORGET},
                          uint32_t{FUSE_INTERRUPT}}) {
    EXPECT_FALSE(AwaitsReply(opcode)) << opcode;
  }
  for (uint32_t opcode : {uint32_t{FUSE_LOOKUP}, uint32_t{FUSE_INIT},
                          uint32_t{FUSE_DESTROY}, uint32_t{FUSE_GETLK}}) {
    EXPECT_TRUE(AwaitsReply(opcode)) << opcode;
  }
}

TEST(FuseWireDecodeTest, AMessageShorterThanItsHeaderIsRefused) {
  std::string message = Message(FUSE_READLINK, "");
  ExpectRefused(message.substr(0, sizeof(fuse_in_header) - 1));
}

TEST(FuseWireDecodeTest, AHeaderWhoseLenIsNotTheMessagesIsRefused) {
  ExpectRefused(Message(FUSE_READLINK, "") + "x");
}

TEST(FuseWireDecodeTest, AnExtensionIsRefused) {
  std::string message = Message(FUSE_READLINK, "");
  fuse_in_header in = {};
  std::memcpy(&in, message.data(), sizeof(in));
  in.total_extlen = 1;
  ExpectRefused(Raw(in));
}

TEST(FuseWireDecodeTest, OnlyInitComesBeforeInit) {
  fuse_init_in init = {.major = FUSE_KERNEL_VERSION,
                       .minor = kMinor,
                       .max_readahead = 0,
                       .flags = 0,
                       .flags2 = 0,
                       .unused = {}};
  std::string message = Message(FUSE_INIT, Raw(init));
  EXPECT_THAT(Decode(message, SessionState::kAwaitingInit), IsOk());
  ExpectRefused(Message(FUSE_READLINK, ""), SessionState::kAwaitingInit);
  ExpectRefused(Message(FUSE_INIT, Raw(init)), SessionState::kInitialized);
}

TEST(FuseWireDecodeTest, InitJoinsFlags2OnlyUnderInitExt) {
  fuse_init_in init = {
      .major = FUSE_KERNEL_VERSION,
      .minor = kMinor,
      .max_readahead = kMaxReadahead,
      .flags = FUSE_ASYNC_READ | FUSE_INIT_EXT,
      .flags2 = static_cast<uint32_t>(FUSE_PASSTHROUGH >> kFlags2Shift),
      .unused = {}};
  std::string message = Message(FUSE_INIT, Raw(init));
  absl::StatusOr<DecodedRequest> decoded =
      Decode(message, SessionState::kAwaitingInit);
  ASSERT_THAT(decoded, IsOk());
  InitOffer offer = std::get<InitRequest>(decoded->body).offer;
  EXPECT_EQ(offer.major, FUSE_KERNEL_VERSION);
  EXPECT_EQ(offer.minor, kMinor);
  EXPECT_EQ(offer.max_readahead, kMaxReadahead);
  EXPECT_EQ(offer.flags, FUSE_ASYNC_READ | FUSE_INIT_EXT | FUSE_PASSTHROUGH);
  EXPECT_TRUE(offer.Offers(InitFlag::kPassthrough));

  init.flags = FUSE_ASYNC_READ;
  std::string plain_message = Message(FUSE_INIT, Raw(init));
  decoded = Decode(plain_message, SessionState::kAwaitingInit);
  ASSERT_THAT(decoded, IsOk());
  EXPECT_EQ(std::get<InitRequest>(decoded->body).offer.flags, FUSE_ASYNC_READ);
}

TEST(FuseWireDecodeTest, ALongerInitIsReadByItsPrefix) {
  fuse_init_in init = {.major = FUSE_KERNEL_VERSION,
                       .minor = kMinor,
                       .max_readahead = kMaxReadahead,
                       .flags = FUSE_ASYNC_READ,
                       .flags2 = 0,
                       .unused = {}};
  // chosen: what a later kernel could append to fuse_init_in.
  std::string grown = Raw(init) + std::string(sizeof(uint64_t), '\x7f');
  std::string message = Message(FUSE_INIT, grown);
  absl::StatusOr<DecodedRequest> decoded =
      Decode(message, SessionState::kAwaitingInit);
  ASSERT_THAT(decoded, IsOk());
  InitOffer offer = std::get<InitRequest>(decoded->body).offer;
  EXPECT_EQ(offer.minor, kMinor);
  EXPECT_EQ(offer.max_readahead, kMaxReadahead);
  EXPECT_EQ(offer.flags, FUSE_ASYNC_READ);
  // A shorter one is still refused.
  ExpectRefused(Message(FUSE_INIT, Raw(init).substr(0, sizeof(init) - 1)),
                SessionState::kAwaitingInit);
}

TEST(FuseWireDecodeTest, AnOpcodeHeaderCutShortIsRefused) {
  fuse_open_in open = {};
  ExpectRefused(Message(FUSE_OPEN, Raw(open).substr(0, sizeof(open) - 1)));
}

// Bytes past a name: a later argument comes as an extension
// (fuse_in_header's total_extlen, struct fuse_ext_header:
// include/uapi/linux/fuse.h, Linux v7.3-rc7), never as bytes after the last
// one.
// Bytes past an opcode header with nothing after it are a grown header
// (ALongerHeaderWithNothingAfterItIsReadByItsPrefix).
TEST(FuseWireDecodeTest, BytesPastTheLastArgumentAreRefused) {
  ExpectRefused(Message(FUSE_LOOKUP, Name("a") + "x"));
}

TEST(FuseWireDecodeTest, ANameWithoutItsNulIsRefused) {
  ExpectRefused(Message(FUSE_LOOKUP, "abc"));
  ExpectRefused(Message(FUSE_SYMLINK, Name("link") + "target"));
}

TEST(FuseWireDecodeTest, AnUnknownOrUnservedOpcodeIsUnsupported) {
  // chosen: an opcode no protocol minor has.
  constexpr uint32_t kUnknownOpcode = 9999;
  for (uint32_t opcode :
       {uint32_t{FUSE_GETLK}, uint32_t{FUSE_SETLK}, uint32_t{FUSE_POLL},
        uint32_t{FUSE_STATX}, uint32_t{FUSE_SYNCFS}, kUnknownOpcode}) {
    SCOPED_TRACE(opcode);
    std::string message = Message(opcode, "xyz");
    absl::StatusOr<DecodedRequest> decoded = Decode(message);
    ASSERT_THAT(decoded, IsOk());
    EXPECT_TRUE(std::holds_alternative<UnsupportedRequest>(decoded->body));
    EXPECT_EQ(decoded->header.opcode, opcode);
  }
}

// ---- Requests with no opcode header ----

TEST(FuseWireDecodeTest, RequestsWithNoArguments) {
  std::string readlink_message = Message(FUSE_READLINK, "");
  DecodeAs<ReadlinkRequest>(readlink_message);
  std::string statfs_message = Message(FUSE_STATFS, "");
  DecodeAs<StatfsRequest>(statfs_message);
  std::string destroy_message = Message(FUSE_DESTROY, "");
  DecodeAs<DestroyRequest>(destroy_message);
}

TEST(FuseWireDecodeTest, NamedRequests) {
  std::string lookup_message = Message(FUSE_LOOKUP, Name("a"));
  EXPECT_EQ(DecodeAs<LookupRequest>(lookup_message).name, "a");
  std::string unlink_message = Message(FUSE_UNLINK, Name("bb"));
  EXPECT_EQ(DecodeAs<UnlinkRequest>(unlink_message).name, "bb");
  std::string rmdir_message = Message(FUSE_RMDIR, Name("ccc"));
  EXPECT_EQ(DecodeAs<RmdirRequest>(rmdir_message).name, "ccc");
  std::string removexattr_message = Message(FUSE_REMOVEXATTR, Name("user.x"));
  EXPECT_EQ(DecodeAs<RemovexattrRequest>(removexattr_message).name, "user.x");
  std::string symlink_message =
      Message(FUSE_SYMLINK, Name("link") + Name("../target"));
  SymlinkRequest symlink = DecodeAs<SymlinkRequest>(symlink_message);
  EXPECT_EQ(symlink.name, "link");
  EXPECT_EQ(symlink.target, "../target");
}

TEST(FuseWireDecodeTest, AnEmptyNameIsAName) {
  std::string lookup_message = Message(FUSE_LOOKUP, Name(""));
  EXPECT_EQ(DecodeAs<LookupRequest>(lookup_message).name, "");
}

// A name has no maximum length here: one longer than NAME_MAX (255) is
// taken whole, as libfuse 3.18.2 took it (strlen of the name);
// the kernel refuses such a name before FUSE sees it (fs/namei.c, Linux
// v7.3-rc7: ENAMETOOLONG).
TEST(FuseWireDecodeTest, ANameLongerThanNameMaxIsTakenWhole) {
  // chosen: beyond NAME_MAX.
  constexpr size_t kLongName = 300;
  std::string name(kLongName, 'n');
  std::string lookup_message = Message(FUSE_LOOKUP, Name(name));
  EXPECT_EQ(DecodeAs<LookupRequest>(lookup_message).name, name);
}

// The header's padding is not read: a nonzero one changes nothing, as
// libfuse 3.18.2 never read it either.
TEST(FuseWireDecodeTest, TheHeadersPaddingIsNotRead) {
  std::string message = Message(FUSE_LOOKUP, Name("a"));
  fuse_in_header in = {};
  std::memcpy(&in, message.data(), sizeof(in));
  // chosen: every bit set.
  constexpr uint16_t kEveryBit = 0xffff;
  in.padding = kEveryBit;
  std::string padded = Raw(in) + message.substr(sizeof(in));
  EXPECT_EQ(DecodeAs<LookupRequest>(padded).name, "a");
}

// ---- Requests on nodes ----

TEST(FuseWireDecodeTest, Forgets) {
  fuse_forget_in forget = {.nlookup = kNlookup};
  std::string forget_message = Message(FUSE_FORGET, Raw(forget));
  EXPECT_EQ(DecodeAs<ForgetRequest>(forget_message).nlookup, kNlookup);

  fuse_batch_forget_in batch = {.count = 2, .dummy = 0};
  fuse_forget_one one = {.nodeid = kForgetNode, .nlookup = kNlookup};
  fuse_forget_one two = {.nodeid = kOtherNode, .nlookup = kOtherNlookup};
  std::string batch_message =
      Message(FUSE_BATCH_FORGET, Raw(batch) + Raw(one) + Raw(two));
  BatchForgetRequest forgets = DecodeAs<BatchForgetRequest>(batch_message);
  ASSERT_EQ(forgets.forgets.size(), 2u);
  EXPECT_EQ(forgets.forgets[0].nodeid, kForgetNode);
  EXPECT_EQ(forgets.forgets[0].nlookup, kNlookup);
  EXPECT_EQ(forgets.forgets[1].nodeid, kOtherNode);
  EXPECT_EQ(forgets.forgets[1].nlookup, kOtherNlookup);
}

TEST(FuseWireDecodeTest, ABatchForgetWhoseCountIsNotItsArrayIsRefused) {
  fuse_forget_one one = {.nodeid = kNode, .nlookup = kNlookup};
  fuse_batch_forget_in batch = {.count = 1, .dummy = 0};
  ExpectRefused(Message(FUSE_BATCH_FORGET, Raw(batch) + Raw(one) + Raw(one)));
  batch.count = 2;
  ExpectRefused(Message(FUSE_BATCH_FORGET, Raw(batch) + Raw(one)));
}

TEST(FuseWireDecodeTest, AnInterruptNamesItsTarget) {
  fuse_interrupt_in interrupt = {.unique = kTargetUnique};
  std::string interrupt_message = Message(FUSE_INTERRUPT, Raw(interrupt));
  EXPECT_EQ(DecodeAs<InterruptRequest>(interrupt_message).target,
            kTargetUnique);
}

TEST(FuseWireDecodeTest, GetattrHasAHandleOnlyUnderGetattrFh) {
  fuse_getattr_in getattr = {.getattr_flags = 0, .dummy = 0, .fh = kFh};
  std::string plain_message = Message(FUSE_GETATTR, Raw(getattr));
  EXPECT_EQ(DecodeAs<GetattrRequest>(plain_message).fh, std::nullopt);
  getattr.getattr_flags = FUSE_GETATTR_FH;
  std::string fh_message = Message(FUSE_GETATTR, Raw(getattr));
  EXPECT_THAT(DecodeAs<GetattrRequest>(fh_message).fh, Optional(kFh));
}

fuse_setattr_in SomeSetattr(uint32_t valid) {
  fuse_setattr_in in = {};
  in.valid = valid;
  in.fh = kFh;
  in.size = kOffset;
  in.mode = kMode;
  in.uid = kOwnerUid;
  in.gid = kOwnerGid;
  in.atime = kTime;
  in.atimensec = kNanoseconds;
  in.mtime = kTime + 1;
  in.mtimensec = kNanoseconds - 1;
  in.ctime = kTime + 2;
  in.ctimensec = kNanoseconds - 2;
  return in;
}

TEST(FuseWireDecodeTest, SetattrCarriesItsValues) {
  std::string mode_message =
      Message(FUSE_SETATTR, Raw(SomeSetattr(FATTR_MODE)));
  SetattrRequest request = DecodeAs<SetattrRequest>(mode_message);
  EXPECT_EQ(request.size, kOffset);
  EXPECT_EQ(request.mode, kMode);
  EXPECT_EQ(request.uid, kOwnerUid);
  EXPECT_EQ(request.gid, kOwnerGid);
  EXPECT_EQ(request.atime, kTime);
  EXPECT_EQ(request.atimensec, kNanoseconds);
  EXPECT_EQ(request.mtime, kTime + 1);
  EXPECT_EQ(request.mtimensec, kNanoseconds - 1);
  EXPECT_EQ(request.ctime, kTime + 2);
  EXPECT_EQ(request.ctimensec, kNanoseconds - 2);
}

TEST(FuseWireDecodeTest, SetattrChangesAreTheKernelsBitsButLockownerAndFh) {
  std::string changes_message = Message(
      FUSE_SETATTR, Raw(SomeSetattr(FATTR_MODE | FATTR_SIZE | FATTR_MTIME_NOW |
                                    FATTR_LOCKOWNER | FATTR_KILL_SUIDGID)));
  SetattrRequest request = DecodeAs<SetattrRequest>(changes_message);
  EXPECT_TRUE(request.changes.mode);
  EXPECT_TRUE(request.changes.size);
  EXPECT_TRUE(request.changes.mtime_now);
  EXPECT_TRUE(request.changes.kill_suidgid);
  EXPECT_FALSE(request.changes.uid);
  EXPECT_FALSE(request.changes.gid);
  EXPECT_FALSE(request.changes.atime);
  EXPECT_FALSE(request.changes.mtime);
  EXPECT_FALSE(request.changes.atime_now);
  EXPECT_FALSE(request.changes.ctime);
  EXPECT_EQ(request.fh, std::nullopt);

  std::string fh_message =
      Message(FUSE_SETATTR,
              Raw(SomeSetattr(FATTR_FH | FATTR_UID | FATTR_GID | FATTR_ATIME |
                              FATTR_MTIME | FATTR_ATIME_NOW | FATTR_CTIME)));
  request = DecodeAs<SetattrRequest>(fh_message);
  EXPECT_THAT(request.fh, Optional(kFh));
  EXPECT_TRUE(request.changes.uid);
  EXPECT_TRUE(request.changes.gid);
  EXPECT_TRUE(request.changes.atime);
  EXPECT_TRUE(request.changes.mtime);
  EXPECT_TRUE(request.changes.atime_now);
  EXPECT_TRUE(request.changes.ctime);
  EXPECT_FALSE(request.changes.mode);
  EXPECT_FALSE(request.changes.size);
  EXPECT_FALSE(request.changes.mtime_now);
  EXPECT_FALSE(request.changes.kill_suidgid);
}

// libfuse 3.18.2's FUSE_SET_ATTR_KILL_SGID, a bit of the valid word no
// FATTR_* names, which libfuse passes on (lib/fuse_lowlevel.c:_do_setattr).
constexpr uint32_t kKillSgidBit = uint32_t{1} << 12;
// chosen: a bit above every FATTR_* (the highest is FATTR_KILL_SUIDGID, bit
// 11: include/uapi/linux/fuse.h, Linux v7.3-rc7), which libfuse masks off.
constexpr uint32_t kLaterBit = uint32_t{1} << 20;

// A valid bit AttrChanges does not name makes the request one that changes
// something dcfs does not make (AttrChanges::unnamed_bits), so it is never
// a SETATTR that sets nothing, which runs a chown(-1, -1)
// (dcfs/backing.h:SetsNothing): bit 12, as libfuse passes it on, and every
// bit above 11, which libfuse would mask off and no kernel sends today. Of
// the FATTR_* bits, FATTR_FH is the handle and FATTR_LOCKOWNER is dropped,
// as libfuse drops it: neither is a change.
TEST(FuseWireDecodeTest, AValidBitNoChangeNamesIsAnUnnamedChange) {
  for (uint32_t bit : {kKillSgidBit, kLaterBit}) {
    SCOPED_TRACE(bit);
    std::string message = Message(FUSE_SETATTR, Raw(SomeSetattr(bit)));
    EXPECT_TRUE(DecodeAs<SetattrRequest>(message).changes.unnamed_bits);
  }
  for (uint32_t bits :
       {uint32_t{0}, uint32_t{FATTR_FH}, uint32_t{FATTR_LOCKOWNER},
        uint32_t{FATTR_MODE | FATTR_UID | FATTR_GID | FATTR_SIZE | FATTR_ATIME |
                 FATTR_MTIME | FATTR_ATIME_NOW | FATTR_MTIME_NOW | FATTR_CTIME |
                 FATTR_KILL_SUIDGID}}) {
    SCOPED_TRACE(bits);
    std::string message = Message(FUSE_SETATTR, Raw(SomeSetattr(bits)));
    EXPECT_FALSE(DecodeAs<SetattrRequest>(message).changes.unnamed_bits);
  }
}

TEST(FuseWireDecodeTest, NamedValidBitsAreTheKernelsBitsOfTheChanges) {
  uint32_t named = FATTR_MODE | FATTR_UID | FATTR_GID | FATTR_SIZE |
                   FATTR_ATIME | FATTR_MTIME | FATTR_ATIME_NOW |
                   FATTR_MTIME_NOW | FATTR_CTIME | FATTR_KILL_SUIDGID;
  for (uint32_t bits :
       {named, uint32_t{FATTR_MODE | FATTR_SIZE}, uint32_t{FATTR_UID}}) {
    std::string message =
        Message(FUSE_SETATTR, Raw(SomeSetattr(bits | FATTR_FH | kLaterBit)));
    EXPECT_EQ(NamedValidBits(DecodeAs<SetattrRequest>(message).changes), bits);
  }
}

TEST(FuseWireDecodeTest, MknodAndMkdirCarryTheUmask) {
  fuse_mknod_in mknod = {
      .mode = S_IFIFO | kMode, .rdev = kRdev, .umask = kUmask, .padding = 0};
  std::string mknod_message = Message(FUSE_MKNOD, Raw(mknod) + Name("p"));
  MknodRequest node = DecodeAs<MknodRequest>(mknod_message);
  EXPECT_EQ(node.name, "p");
  EXPECT_EQ(node.mode, S_IFIFO | kMode);
  EXPECT_EQ(node.rdev, kRdev);
  EXPECT_EQ(node.umask, kUmask);

  fuse_mkdir_in mkdir = {.mode = kMode, .umask = kUmask};
  std::string mkdir_message = Message(FUSE_MKDIR, Raw(mkdir) + Name("d"));
  MkdirRequest dir = DecodeAs<MkdirRequest>(mkdir_message);
  EXPECT_EQ(dir.name, "d");
  EXPECT_EQ(dir.mode, kMode);
  EXPECT_EQ(dir.umask, kUmask);
}

TEST(FuseWireDecodeTest, RenamesAndLink) {
  fuse_rename_in rename = {.newdir = kOtherNode};
  std::string rename_message =
      Message(FUSE_RENAME, Raw(rename) + Name("old") + Name("new"));
  RenameRequest plain = DecodeAs<RenameRequest>(rename_message);
  EXPECT_EQ(plain.newdir, kOtherNode);
  EXPECT_EQ(plain.flags, 0u);
  EXPECT_EQ(plain.oldname, "old");
  EXPECT_EQ(plain.newname, "new");

  fuse_rename2_in rename2 = {
      .newdir = kOtherNode, .flags = kRenameFlags, .padding = 0};
  std::string rename2_message =
      Message(FUSE_RENAME2, Raw(rename2) + Name("a") + Name("b"));
  RenameRequest second = DecodeAs<RenameRequest>(rename2_message);
  EXPECT_EQ(second.newdir, kOtherNode);
  EXPECT_EQ(second.flags, kRenameFlags);
  EXPECT_EQ(second.oldname, "a");
  EXPECT_EQ(second.newname, "b");
  ExpectRefused(Message(FUSE_RENAME2, Raw(rename2) + Name("a")));

  fuse_link_in link = {.oldnodeid = kOtherNode};
  std::string link_message = Message(FUSE_LINK, Raw(link) + Name("l"));
  LinkRequest linked = DecodeAs<LinkRequest>(link_message);
  EXPECT_EQ(linked.oldnodeid, kOtherNode);
  EXPECT_EQ(linked.newname, "l");
}

TEST(FuseWireDecodeTest, CreateAndTmpfile) {
  fuse_create_in create = {
      .flags = kOpenFlags, .mode = kMode, .umask = kUmask, .open_flags = 0};
  std::string create_message = Message(FUSE_CREATE, Raw(create) + Name("f"));
  CreateRequest created = DecodeAs<CreateRequest>(create_message);
  EXPECT_EQ(created.name, "f");
  EXPECT_EQ(created.flags, kOpenFlags);
  EXPECT_EQ(created.mode, kMode);
  EXPECT_EQ(created.umask, kUmask);

  std::string tmpfile_message = Message(FUSE_TMPFILE, Raw(create) + Name("/"));
  TmpfileRequest tmpfile = DecodeAs<TmpfileRequest>(tmpfile_message);
  EXPECT_EQ(tmpfile.flags, kOpenFlags);
  EXPECT_EQ(tmpfile.mode, kMode);
  EXPECT_EQ(tmpfile.umask, kUmask);
  ExpectRefused(Message(FUSE_TMPFILE, Raw(create)));
}

TEST(FuseWireDecodeTest, AccessAndXattrs) {
  fuse_access_in access = {.mask = kAccessMask, .padding = 0};
  std::string access_message = Message(FUSE_ACCESS, Raw(access));
  EXPECT_EQ(DecodeAs<AccessRequest>(access_message).mask, kAccessMask);

  fuse_getxattr_in getxattr = {.size = kSize, .padding = 0};
  std::string getxattr_message =
      Message(FUSE_GETXATTR, Raw(getxattr) + Name("user.a"));
  GetxattrRequest get = DecodeAs<GetxattrRequest>(getxattr_message);
  EXPECT_EQ(get.name, "user.a");
  EXPECT_EQ(get.size, kSize);
  std::string listxattr_message = Message(FUSE_LISTXATTR, Raw(getxattr));
  EXPECT_EQ(DecodeAs<ListxattrRequest>(listxattr_message).size, kSize);
}

TEST(FuseWireDecodeTest, SetxattrHasTheShortHeaderAndItsValue) {
  fuse_setxattr_in in = {.size = static_cast<uint32_t>(kData.size()),
                         .flags = kXattrFlags,
                         .setxattr_flags = 0,
                         .padding = 0};
  std::string header = Raw(in).substr(0, FUSE_COMPAT_SETXATTR_IN_SIZE);
  std::string setxattr_message =
      Message(FUSE_SETXATTR, header + Name("user.v") + std::string(kData));
  SetxattrRequest request = DecodeAs<SetxattrRequest>(setxattr_message);
  EXPECT_EQ(request.name, "user.v");
  EXPECT_EQ(View(request.value), kData);
  EXPECT_EQ(request.flags, kXattrFlags);
  ExpectRefused(Message(FUSE_SETXATTR, header + Name("user.v") + "hell"));
  ExpectRefused(Message(FUSE_SETXATTR, header + Name("user.v") + "hello!"));
}

// ---- Requests on handles ----

TEST(FuseWireDecodeTest, Opens) {
  fuse_open_in open = {.flags = kOpenFlags,
                       .open_flags = FUSE_OPEN_KILL_SUIDGID};
  std::string open_message = Message(FUSE_OPEN, Raw(open));
  EXPECT_EQ(DecodeAs<OpenRequest>(open_message).flags, kOpenFlags);
  std::string opendir_message = Message(FUSE_OPENDIR, Raw(open));
  EXPECT_EQ(DecodeAs<OpendirRequest>(opendir_message).flags, kOpenFlags);
}

TEST(FuseWireDecodeTest, Reads) {
  fuse_read_in read = {.fh = kFh,
                       .offset = kOffset,
                       .size = kSize,
                       .read_flags = 0,
                       .lock_owner = 0,
                       .flags = kOpenFlags,
                       .padding = 0};
  std::string read_message = Message(FUSE_READ, Raw(read));
  ReadRequest file = DecodeAs<ReadRequest>(read_message);
  EXPECT_EQ(file.fh, kFh);
  EXPECT_EQ(file.offset, kOffset);
  EXPECT_EQ(file.size, kSize);
  EXPECT_EQ(file.flags, kOpenFlags);

  std::string readdir_message = Message(FUSE_READDIR, Raw(read));
  ReaddirRequest dir = DecodeAs<ReaddirRequest>(readdir_message);
  EXPECT_EQ(dir.fh, kFh);
  EXPECT_EQ(dir.offset, kOffset);
  EXPECT_EQ(dir.size, kSize);
  std::string readdirplus_message = Message(FUSE_READDIRPLUS, Raw(read));
  ReaddirplusRequest plus = DecodeAs<ReaddirplusRequest>(readdirplus_message);
  EXPECT_EQ(plus.fh, kFh);
  EXPECT_EQ(plus.offset, kOffset);
  EXPECT_EQ(plus.size, kSize);
}

TEST(FuseWireDecodeTest, AWriteCarriesItsData) {
  fuse_write_in write = {.fh = kFh,
                         .offset = kOffset,
                         .size = static_cast<uint32_t>(kData.size()),
                         .write_flags = FUSE_WRITE_CACHE,
                         .lock_owner = 0,
                         .flags = kOpenFlags,
                         .padding = 0};
  std::string write_message =
      Message(FUSE_WRITE, Raw(write) + std::string(kData));
  WriteRequest request = DecodeAs<WriteRequest>(write_message);
  EXPECT_EQ(request.fh, kFh);
  EXPECT_EQ(request.offset, kOffset);
  EXPECT_EQ(View(request.data), kData);
  EXPECT_EQ(request.flags, kOpenFlags);
  EXPECT_TRUE(request.cache);

  write.write_flags = FUSE_WRITE_KILL_SUIDGID;
  std::string uncached_message =
      Message(FUSE_WRITE, Raw(write) + std::string(kData));
  EXPECT_FALSE(DecodeAs<WriteRequest>(uncached_message).cache);
}

TEST(FuseWireDecodeTest, AWriteWhoseSizeIsNotItsDataIsRefused) {
  fuse_write_in write = {.fh = 0,
                         .offset = 0,
                         .size = static_cast<uint32_t>(kData.size()),
                         .write_flags = 0,
                         .lock_owner = 0,
                         .flags = 0,
                         .padding = 0};
  ExpectRefused(Message(FUSE_WRITE, Raw(write) + "hell"));
  ExpectRefused(Message(FUSE_WRITE, Raw(write) + "hello!"));
}

TEST(FuseWireDecodeTest, Releases) {
  fuse_release_in release = {
      .fh = kFh,
      .flags = kOpenFlags,
      .release_flags = FUSE_RELEASE_FLUSH | FUSE_RELEASE_FLOCK_UNLOCK,
      .lock_owner = kLockOwner};
  std::string release_message = Message(FUSE_RELEASE, Raw(release));
  ReleaseRequest file = DecodeAs<ReleaseRequest>(release_message);
  EXPECT_EQ(file.fh, kFh);
  EXPECT_EQ(file.flags, kOpenFlags);
  EXPECT_TRUE(file.flush);
  EXPECT_TRUE(file.flock_unlock);
  EXPECT_EQ(file.lock_owner, kLockOwner);
  release.release_flags = 0;
  std::string plain_release_message = Message(FUSE_RELEASE, Raw(release));
  file = DecodeAs<ReleaseRequest>(plain_release_message);
  EXPECT_FALSE(file.flush);
  EXPECT_FALSE(file.flock_unlock);

  std::string releasedir_message = Message(FUSE_RELEASEDIR, Raw(release));
  ReleasedirRequest dir = DecodeAs<ReleasedirRequest>(releasedir_message);
  EXPECT_EQ(dir.fh, kFh);
  EXPECT_EQ(dir.flags, kOpenFlags);
}

TEST(FuseWireDecodeTest, SyncsAndFlush) {
  fuse_fsync_in fsync = {
      .fh = kFh, .fsync_flags = FUSE_FSYNC_FDATASYNC, .padding = 0};
  std::string fsync_message = Message(FUSE_FSYNC, Raw(fsync));
  FsyncRequest file = DecodeAs<FsyncRequest>(fsync_message);
  EXPECT_EQ(file.fh, kFh);
  EXPECT_TRUE(file.datasync);
  std::string fsyncdir_message = Message(FUSE_FSYNCDIR, Raw(fsync));
  FsyncdirRequest dir = DecodeAs<FsyncdirRequest>(fsyncdir_message);
  EXPECT_EQ(dir.fh, kFh);
  EXPECT_TRUE(dir.datasync);
  fsync.fsync_flags = 0;
  std::string plain_fsync_message = Message(FUSE_FSYNC, Raw(fsync));
  EXPECT_FALSE(DecodeAs<FsyncRequest>(plain_fsync_message).datasync);
  std::string plain_fsyncdir_message = Message(FUSE_FSYNCDIR, Raw(fsync));
  EXPECT_FALSE(DecodeAs<FsyncdirRequest>(plain_fsyncdir_message).datasync);

  fuse_flush_in flush = {
      .fh = kFh, .unused = 0, .padding = 0, .lock_owner = kLockOwner};
  std::string flush_message = Message(FUSE_FLUSH, Raw(flush));
  FlushRequest flushed = DecodeAs<FlushRequest>(flush_message);
  EXPECT_EQ(flushed.fh, kFh);
  EXPECT_EQ(flushed.lock_owner, kLockOwner);
}

TEST(FuseWireDecodeTest, AnIoctlCarriesItsInput) {
  fuse_ioctl_in ioctl = {.fh = kFh,
                         .flags = FUSE_IOCTL_DIR,
                         .cmd = kIoctlCmd,
                         .arg = kIoctlArg,
                         .in_size = static_cast<uint32_t>(kData.size()),
                         .out_size = kIoctlOutSize};
  std::string ioctl_message =
      Message(FUSE_IOCTL, Raw(ioctl) + std::string(kData));
  FuseIoctlRequest request = DecodeAs<FuseIoctlRequest>(ioctl_message);
  EXPECT_EQ(request.fh, kFh);
  EXPECT_EQ(request.flags, FUSE_IOCTL_DIR);
  EXPECT_EQ(request.cmd, kIoctlCmd);
  EXPECT_EQ(request.arg, kIoctlArg);
  EXPECT_EQ(View(request.in), kData);
  EXPECT_EQ(request.out_size, kIoctlOutSize);
  ExpectRefused(Message(FUSE_IOCTL, Raw(ioctl) + "hell"));
}

TEST(FuseWireDecodeTest, FallocateAndLseek) {
  fuse_fallocate_in fallocate = {.fh = kFh,
                                 .offset = kOffset,
                                 .length = kSize,
                                 .mode = kFallocateMode,
                                 .padding = 0};
  std::string fallocate_message = Message(FUSE_FALLOCATE, Raw(fallocate));
  FallocateRequest allocated = DecodeAs<FallocateRequest>(fallocate_message);
  EXPECT_EQ(allocated.fh, kFh);
  EXPECT_EQ(allocated.offset, kOffset);
  EXPECT_EQ(allocated.length, kSize);
  EXPECT_EQ(allocated.mode, kFallocateMode);

  fuse_lseek_in lseek = {
      .fh = kFh, .offset = kOffset, .whence = kWhence, .padding = 0};
  std::string lseek_message = Message(FUSE_LSEEK, Raw(lseek));
  LseekRequest sought = DecodeAs<LseekRequest>(lseek_message);
  EXPECT_EQ(sought.fh, kFh);
  EXPECT_EQ(sought.offset, static_cast<int64_t>(kOffset));
  EXPECT_EQ(sought.whence, kWhence);
}

TEST(FuseWireDecodeTest, ANarrowCopyIsClampedAndAWideOneIsNot) {
  fuse_copy_file_range_in copy = {.fh_in = kFh,
                                  .off_in = kOffset,
                                  .nodeid_out = kOtherNode,
                                  .fh_out = kOtherFh,
                                  .off_out = kSize,
                                  .len = kNarrowCopyLimit + 1,
                                  .flags = kCopyFlags};
  std::string narrow_message = Message(FUSE_COPY_FILE_RANGE, Raw(copy));
  CopyFileRangeRequest narrow = DecodeAs<CopyFileRangeRequest>(narrow_message);
  EXPECT_EQ(narrow.flags, kCopyFlags);
  EXPECT_EQ(narrow.fh_in, kFh);
  EXPECT_EQ(narrow.off_in, static_cast<int64_t>(kOffset));
  EXPECT_EQ(narrow.nodeid_out, kOtherNode);
  EXPECT_EQ(narrow.fh_out, kOtherFh);
  EXPECT_EQ(narrow.off_out, static_cast<int64_t>(kSize));
  EXPECT_EQ(narrow.length, kNarrowCopyLimit);
  EXPECT_EQ(narrow.width, CopyWidth::kNarrow);

  copy.len = kNarrowCopyLimit;
  std::string clamped_message = Message(FUSE_COPY_FILE_RANGE, Raw(copy));
  EXPECT_EQ(DecodeAs<CopyFileRangeRequest>(clamped_message).length,
            kNarrowCopyLimit);

  copy.len = kLarge;
  std::string wide_message = Message(FUSE_COPY_FILE_RANGE_64, Raw(copy));
  CopyFileRangeRequest wide = DecodeAs<CopyFileRangeRequest>(wide_message);
  EXPECT_EQ(wide.length, kLarge);
  EXPECT_EQ(wide.width, CopyWidth::kWide);
}

// ---- Refusals, opcode by opcode ----

// The protocol minor dcfs requires is 41 (Linux 6.12), and from there on the
// kernel sends every opcode header at its full size: its size cuts by minor
// are all below it (fs/fuse/dev.c:fuse_prepare_request's `minor < 4`, `< 9`
// and `< 12`, fs/fuse/file.c:fuse_write_args_fill's `< 9`, fs/fuse/dev.c:
// fuse_read_forget's `< 16`, Linux v7.3-rc7 and v6.12). The one short form
// left is SETXATTR's, which depends on the flag FUSE_SETXATTR_EXT that dcfs
// never grants (fs/fuse/xattr.c:fuse_setxattr), so the decoder takes no
// other.

// An opcode whose arguments are one struct and nothing else.
struct Fixed {
  Fixed(uint32_t opcode_in, std::string args_in)
      : opcode(opcode_in), args(std::move(args_in)) {}
  uint32_t opcode;
  std::string args;
};

std::vector<Fixed> FixedRequests() {
  return {
      {FUSE_FORGET, Raw(fuse_forget_in{})},
      {FUSE_INTERRUPT, Raw(fuse_interrupt_in{})},
      {FUSE_GETATTR, Raw(fuse_getattr_in{})},
      {FUSE_SETATTR, Raw(fuse_setattr_in{})},
      {FUSE_ACCESS, Raw(fuse_access_in{})},
      {FUSE_OPEN, Raw(fuse_open_in{})},
      {FUSE_OPENDIR, Raw(fuse_open_in{})},
      {FUSE_READ, Raw(fuse_read_in{})},
      {FUSE_READDIR, Raw(fuse_read_in{})},
      {FUSE_READDIRPLUS, Raw(fuse_read_in{})},
      {FUSE_WRITE, Raw(fuse_write_in{})},
      {FUSE_RELEASE, Raw(fuse_release_in{})},
      {FUSE_RELEASEDIR, Raw(fuse_release_in{})},
      {FUSE_FSYNC, Raw(fuse_fsync_in{})},
      {FUSE_FSYNCDIR, Raw(fuse_fsync_in{})},
      {FUSE_FLUSH, Raw(fuse_flush_in{})},
      {FUSE_IOCTL, Raw(fuse_ioctl_in{})},
      {FUSE_FALLOCATE, Raw(fuse_fallocate_in{})},
      {FUSE_LSEEK, Raw(fuse_lseek_in{})},
      {FUSE_COPY_FILE_RANGE, Raw(fuse_copy_file_range_in{})},
      {FUSE_COPY_FILE_RANGE_64, Raw(fuse_copy_file_range_in{})},
      {FUSE_LISTXATTR, Raw(fuse_getxattr_in{})},
      {FUSE_BATCH_FORGET, Raw(fuse_batch_forget_in{})},
  };
}

TEST(FuseWireDecodeTest, EveryFixedRequestIsAcceptedWhole) {
  for (const Fixed &request : FixedRequests()) {
    SCOPED_TRACE(request.opcode);
    std::string message = Message(request.opcode, request.args);
    absl::StatusOr<DecodedRequest> decoded = Decode(message);
    EXPECT_THAT(decoded, IsOk());
    if (decoded.ok()) {
      EXPECT_FALSE(std::holds_alternative<UnsupportedRequest>(decoded->body));
    }
  }
}

TEST(FuseWireDecodeTest, EveryOpcodeHeaderCutShortIsRefused) {
  for (const Fixed &request : FixedRequests()) {
    SCOPED_TRACE(request.opcode);
    ExpectRefused(Message(request.opcode,
                          request.args.substr(0, request.args.size() - 1)));
    ExpectRefused(Message(request.opcode, ""));
  }
}

// Whether a payload follows `opcode`'s header: WRITE's data, IOCTL's input,
// BATCH_FORGET's array (empty in FixedRequests).
bool APayloadFollows(uint32_t opcode) {
  return opcode == FUSE_WRITE || opcode == FUSE_IOCTL ||
         opcode == FUSE_BATCH_FORGET;
}

// What a later kernel appends to a struct it grows at its end.
std::string Grown(std::string_view args) {
  // chosen: one 64-bit field's worth, none of whose bytes is zero.
  constexpr size_t kGrowth = sizeof(uint64_t);
  return std::string(args) + std::string(kGrowth, '\x7f');
}

// The kernel grows a struct at its end and sends it grown to a daemon of
// any minor where nothing follows it (fuse_read_in at 7.9 has no
// FUSE_COMPAT_*_IN_SIZE: include/uapi/linux/fuse.h, Linux v7.3-rc7); libfuse
// 3.18.2 reads the prefix. Where a name or data follows, the kernel sends
// the size the daemon's minor knows (fs/fuse/dev.c:fuse_adjust_compat,
// fs/fuse/file.c:fuse_write_args_fill, fs/fuse/xattr.c:fuse_setxattr), and
// a longer header could not be told from the payload: such a request is
// taken at its exact size (AGrownHeaderBeforeAPayloadIsRefused).
TEST(FuseWireDecodeTest, ALongerHeaderWithNothingAfterItIsReadByItsPrefix) {
  std::vector<Fixed> requests = FixedRequests();
  for (uint32_t opcode : {uint32_t{FUSE_READLINK}, uint32_t{FUSE_STATFS},
                          uint32_t{FUSE_DESTROY}}) {
    requests.emplace_back(opcode, "");
  }
  for (const Fixed &request : requests) {
    if (APayloadFollows(request.opcode)) continue;
    SCOPED_TRACE(request.opcode);
    std::string whole = Message(request.opcode, request.args);
    std::string grown = Message(request.opcode, Grown(request.args));
    absl::StatusOr<DecodedRequest> want = Decode(whole);
    ASSERT_THAT(want, IsOk());
    absl::StatusOr<DecodedRequest> got = Decode(grown);
    ASSERT_THAT(got, IsOk());
    EXPECT_EQ(Describe(*got), Describe(*want));
  }
}

// A header followed by data or an array is taken at its exact size: a
// longer one is refused, its bytes being taken for the payload's.
TEST(FuseWireDecodeTest, AGrownHeaderBeforeAPayloadIsRefused) {
  for (const Fixed &request : FixedRequests()) {
    if (!APayloadFollows(request.opcode)) continue;
    SCOPED_TRACE(request.opcode);
    ExpectRefused(Message(request.opcode, request.args + "x"));
  }
}

// An opcode whose arguments are an opcode header (maybe empty), then `names`
// names.
struct Named {
  Named(uint32_t opcode_in, std::string header_in, int names_in)
      : opcode(opcode_in), header(std::move(header_in)), names(names_in) {}
  uint32_t opcode;
  std::string header;
  int names;
};

std::vector<Named> NamedRequests() {
  return {
      {FUSE_LOOKUP, "", 1},
      {FUSE_UNLINK, "", 1},
      {FUSE_RMDIR, "", 1},
      {FUSE_REMOVEXATTR, "", 1},
      {FUSE_SYMLINK, "", 2},
      {FUSE_MKNOD, Raw(fuse_mknod_in{}), 1},
      {FUSE_MKDIR, Raw(fuse_mkdir_in{}), 1},
      {FUSE_RENAME, Raw(fuse_rename_in{}), 2},
      {FUSE_RENAME2, Raw(fuse_rename2_in{}), 2},
      {FUSE_LINK, Raw(fuse_link_in{}), 1},
      {FUSE_CREATE, Raw(fuse_create_in{}), 1},
      {FUSE_TMPFILE, Raw(fuse_create_in{}), 1},
      {FUSE_GETXATTR, Raw(fuse_getxattr_in{}), 1},
  };
}

std::string Names(int count) {
  std::string names;
  for (int i = 0; i < count; ++i) names += Name("n");
  return names;
}

TEST(FuseWireDecodeTest, EveryNamedRequestTakesExactlyItsNames) {
  for (const Named &request : NamedRequests()) {
    SCOPED_TRACE(request.opcode);
    std::string whole = request.header + Names(request.names);
    std::string whole_message = Message(request.opcode, whole);
    EXPECT_THAT(Decode(whole_message), IsOk());
    // One name too many, one too few, and the last without its NUL.
    ExpectRefused(Message(request.opcode, whole + Name("n")));
    ExpectRefused(
        Message(request.opcode, request.header + Names(request.names - 1)));
    ExpectRefused(Message(request.opcode, whole.substr(0, whole.size() - 1)));
    // The opcode header cut short, with no name after it.
    if (!request.header.empty()) {
      ExpectRefused(Message(
          request.opcode, request.header.substr(0, request.header.size() - 1)));
    }
  }
}

// A grown opcode header before a name cannot be told from the name: the
// kernel sends such a header at the size the daemon's minor knows
// (FUSE_COMPAT_MKNOD_IN_SIZE: fs/fuse/dev.c:fuse_adjust_compat, Linux
// v7.3-rc7), so none comes from a correct kernel. If one came, its new
// fields are read as the name: zeros end the (empty) first name early and
// leave bytes after the last, refused; other bytes start the name, which
// is then misread.
TEST(FuseWireDecodeTest, AGrownHeaderBeforeANameIsReadAsTheName) {
  for (const Named &request : NamedRequests()) {
    if (request.header.empty()) continue;
    SCOPED_TRACE(request.opcode);
    // chosen: one 64-bit field's worth of growth.
    constexpr size_t kGrowth = sizeof(uint64_t);
    std::string names = Names(request.names);
    ExpectRefused(Message(request.opcode,
                          request.header + std::string(kGrowth, '\0') + names));
    std::string misread_message = Message(
        request.opcode, request.header + std::string(kGrowth, 'g') + names);
    EXPECT_THAT(Decode(misread_message), IsOk());
  }
}

TEST(FuseWireDecodeTest, ABatchForgetOfNoForgetsIsEmpty) {
  fuse_batch_forget_in batch = {.count = 0, .dummy = 0};
  std::string message = Message(FUSE_BATCH_FORGET, Raw(batch));
  EXPECT_TRUE(DecodeAs<BatchForgetRequest>(message).forgets.empty());
}

TEST(FuseWireDecodeTest, ALengthThatOverrunsTheMessageIsRefused) {
  fuse_forget_one one = {.nodeid = kNode, .nlookup = kNlookup};
  fuse_batch_forget_in batch = {.count = std::numeric_limits<uint32_t>::max(),
                                .dummy = 0};
  ExpectRefused(Message(FUSE_BATCH_FORGET, Raw(batch) + Raw(one)));
  ExpectRefused(Message(FUSE_BATCH_FORGET, Raw(batch)));
  // A half forget at the end of the array.
  batch.count = 1;
  ExpectRefused(
      Message(FUSE_BATCH_FORGET, Raw(batch) + Raw(one) + std::string(1, 'x')));

  fuse_write_in write = {.fh = 0,
                         .offset = 0,
                         .size = std::numeric_limits<uint32_t>::max(),
                         .write_flags = 0,
                         .lock_owner = 0,
                         .flags = 0,
                         .padding = 0};
  ExpectRefused(Message(FUSE_WRITE, Raw(write) + std::string(kData)));
  fuse_ioctl_in ioctl = {.fh = 0,
                         .flags = 0,
                         .cmd = 0,
                         .arg = 0,
                         .in_size = std::numeric_limits<uint32_t>::max(),
                         .out_size = 0};
  ExpectRefused(Message(FUSE_IOCTL, Raw(ioctl) + std::string(kData)));
  fuse_setxattr_in setxattr = {.size = std::numeric_limits<uint32_t>::max(),
                               .flags = 0,
                               .setxattr_flags = 0,
                               .padding = 0};
  std::string header = Raw(setxattr).substr(0, FUSE_COMPAT_SETXATTR_IN_SIZE);
  ExpectRefused(
      Message(FUSE_SETXATTR, header + Name("user.v") + std::string(kData)));
}

TEST(FuseWireDecodeTest, AnIoctlWithNoInputHasNoData) {
  fuse_ioctl_in ioctl = {.fh = kFh,
                         .flags = 0,
                         .cmd = kIoctlCmd,
                         .arg = kIoctlArg,
                         .in_size = 0,
                         .out_size = kIoctlOutSize};
  std::string message = Message(FUSE_IOCTL, Raw(ioctl));
  FuseIoctlRequest request = DecodeAs<FuseIoctlRequest>(message);
  EXPECT_EQ(request.cmd, kIoctlCmd);
  EXPECT_TRUE(request.in.empty());
  EXPECT_EQ(request.out_size, kIoctlOutSize);
  // Data the header does not announce.
  ExpectRefused(Message(FUSE_IOCTL, Raw(ioctl) + std::string(kData)));
}

TEST(FuseWireDecodeTest, ASetxattrWithNoValueHasNoData) {
  fuse_setxattr_in in = {
      .size = 0, .flags = kXattrFlags, .setxattr_flags = 0, .padding = 0};
  std::string header = Raw(in).substr(0, FUSE_COMPAT_SETXATTR_IN_SIZE);
  std::string message = Message(FUSE_SETXATTR, header + Name("user.e"));
  SetxattrRequest request = DecodeAs<SetxattrRequest>(message);
  EXPECT_EQ(request.name, "user.e");
  EXPECT_TRUE(request.value.empty());
}

// The kernel sends the longer fuse_setxattr_in only where the INIT reply
// granted FUSE_SETXATTR_EXT, which dcfs never does; if one came, its
// setxattr_flags and padding would sit where the name starts, and the sizes
// would not add up.
TEST(FuseWireDecodeTest, TheGrantedLongSetxattrHeaderIsRefused) {
  fuse_setxattr_in in = {.size = static_cast<uint32_t>(kData.size()),
                         .flags = kXattrFlags,
                         .setxattr_flags = 1,
                         .padding = 0};
  ExpectRefused(
      Message(FUSE_SETXATTR, Raw(in) + Name("user.v") + std::string(kData)));
  // And a header cut short of even the short form.
  ExpectRefused(Message(FUSE_SETXATTR,
                        Raw(in).substr(0, FUSE_COMPAT_SETXATTR_IN_SIZE - 1)));
}

TEST(FuseWireDecodeTest, ANegativeCopyOrSeekOffsetIsNegative) {
  fuse_lseek_in lseek = {.fh = kFh,
                         .offset = static_cast<uint64_t>(int64_t{-1}),
                         .whence = kWhence,
                         .padding = 0};
  std::string lseek_message = Message(FUSE_LSEEK, Raw(lseek));
  EXPECT_EQ(DecodeAs<LseekRequest>(lseek_message).offset, -1);
  fuse_copy_file_range_in copy = {.fh_in = 0,
                                  .off_in = static_cast<uint64_t>(int64_t{-1}),
                                  .nodeid_out = 0,
                                  .fh_out = 0,
                                  .off_out = static_cast<uint64_t>(int64_t{-2}),
                                  .len = 1,
                                  .flags = 0};
  std::string copy_message = Message(FUSE_COPY_FILE_RANGE, Raw(copy));
  CopyFileRangeRequest request = DecodeAs<CopyFileRangeRequest>(copy_message);
  EXPECT_EQ(request.off_in, -1);
  EXPECT_EQ(request.off_out, -2);
  EXPECT_EQ(request.length, 1u);
}

// ---- Timeouts and errors ----

TEST(FuseWireTimeoutTest, ConvertsExactly) {
  // chosen: a whole number of seconds, and one and a half.
  constexpr int64_t kSeconds = 5;
  constexpr int64_t kSecondAndAHalf = 1500;
  constexpr uint32_t kHalfSecond = 500'000'000;
  EXPECT_EQ(ToWireTimeout(absl::ZeroDuration()), (WireTimeout{0, 0}));
  EXPECT_EQ(ToWireTimeout(absl::Seconds(-1)), (WireTimeout{0, 0}));
  EXPECT_EQ(ToWireTimeout(-absl::InfiniteDuration()), (WireTimeout{0, 0}));
  EXPECT_EQ(ToWireTimeout(absl::Seconds(kSeconds)), (WireTimeout{kSeconds, 0}));
  EXPECT_EQ(ToWireTimeout(absl::Milliseconds(kSecondAndAHalf)),
            (WireTimeout{1, kHalfSecond}));
  // A double holds 2^53 + 1 seconds and one nanosecond no better than 2^53
  // seconds; the exact conversion keeps both.
  constexpr int64_t kBeyondADouble = (int64_t{1} << 53) + 1;
  EXPECT_EQ(ToWireTimeout(absl::Seconds(kBeyondADouble) + absl::Nanoseconds(1)),
            (WireTimeout{kBeyondADouble, 1}));
}

TEST(FuseWireTimeoutTest, InfinityIsTheLongestTimeout) {
  EXPECT_EQ(ToWireTimeout(absl::InfiniteDuration()),
            (WireTimeout{std::numeric_limits<uint64_t>::max(), kNanoseconds}));
}

// The errnum of FromErrno(errnum), or -1 if it refused it.
int ErrnumOf(int errnum) {
  absl::StatusOr<ReplyError> error = ReplyError::FromErrno(errnum);
  return error.ok() ? error->errnum() : -1;
}

TEST(FuseWireErrorTest, AnErrnoOutsideTheKernelsRangeIsErange) {
  // The kernel's bound: fs/fuse/dev.c:fuse_dev_do_write, Linux v7.3-rc7.
  constexpr int kLargest = 511;
  EXPECT_EQ(ErrnumOf(ENOENT), ENOENT);
  EXPECT_EQ(ErrnumOf(1), 1);
  EXPECT_EQ(ErrnumOf(kLargest), kLargest);
  EXPECT_EQ(ErrnumOf(kLargest + 1), ERANGE);
  EXPECT_EQ(ErrnumOf(-EIO), ERANGE);
}

// libfuse's fuse_reply_err(req, 0) is a success, so an error of 0 would turn
// a successful RELEASE or UNLINK into a failure: it is refused.
TEST(FuseWireErrorTest, ZeroIsNoError) {
  EXPECT_THAT(ReplyError::FromErrno(0),
              absl_testing::StatusIs(absl::StatusCode::kInvalidArgument));
}

// ---- Replies ----

template <typename T, size_t kSize>
T As(const WireBytes<kSize> &bytes) {
  static_assert(sizeof(T) == kSize);
  T value = {};
  std::memcpy(&value, bytes.data(), sizeof(T));
  return value;
}

// A stat with every field the wire carries set, a time before 1970, and
// the largest device number the wire carries.
struct stat SomeStat() {
  // chosen: an inode number that needs all 64 bits.
  constexpr ino_t kIno = 0x1122334455667788;
  struct stat st = {};
  st.st_ino = kIno;
  st.st_mode = S_IFREG | kMode;
  st.st_nlink = 2;
  st.st_uid = kUid;
  st.st_gid = kGid;
  st.st_rdev = makedev(kLargestMajor, kLargestMinor);
  st.st_size = kOffset;
  st.st_blksize = kSize;
  st.st_blocks = kNlookup;
  st.st_atim = {.tv_sec = -1, .tv_nsec = 1};
  st.st_mtim = {.tv_sec = kTime, .tv_nsec = 2};
  st.st_ctim = {.tv_sec = kTime + 1, .tv_nsec = kNanoseconds};
  return st;
}

void ExpectAttrOf(const fuse_attr &attr, const struct stat &st) {
  EXPECT_EQ(attr.ino, st.st_ino);
  EXPECT_EQ(attr.mode, st.st_mode);
  EXPECT_EQ(attr.nlink, st.st_nlink);
  EXPECT_EQ(attr.uid, st.st_uid);
  EXPECT_EQ(attr.gid, st.st_gid);
  // The kernel's new_encode_dev of the same device: the minor's low byte,
  // the major, then the minor's upper bits (include/linux/kdev_t.h, Linux
  // v7.3-rc7), which is glibc's dev_t's low 32 bits for every major below
  // 2^12 and minor below 2^20.
  constexpr uint32_t kMinorLowBits = 0xff;
  constexpr int kMajorShift = 8;
  constexpr int kMinorHighShift = 12;
  uint32_t major = gnu_dev_major(st.st_rdev);
  uint32_t minor = gnu_dev_minor(st.st_rdev);
  EXPECT_EQ(attr.rdev, (minor & kMinorLowBits) | (major << kMajorShift) |
                           ((minor & ~kMinorLowBits) << kMinorHighShift));
  EXPECT_EQ(attr.size, static_cast<uint64_t>(st.st_size));
  EXPECT_EQ(attr.blksize, static_cast<uint32_t>(st.st_blksize));
  EXPECT_EQ(attr.blocks, static_cast<uint64_t>(st.st_blocks));
  EXPECT_EQ(attr.atime, static_cast<uint64_t>(st.st_atim.tv_sec));
  EXPECT_EQ(attr.atimensec, st.st_atim.tv_nsec);
  EXPECT_EQ(attr.mtime, static_cast<uint64_t>(st.st_mtim.tv_sec));
  EXPECT_EQ(attr.mtimensec, st.st_mtim.tv_nsec);
  EXPECT_EQ(attr.ctime, static_cast<uint64_t>(st.st_ctim.tv_sec));
  EXPECT_EQ(attr.ctimensec, st.st_ctim.tv_nsec);
  EXPECT_EQ(attr.flags, 0u);
}

EntryReply SomeEntry() {
  // chosen: a timeout with nanoseconds.
  constexpr int64_t kAttrMilliseconds = 2500;
  return {.nodeid = kNode,
          .generation = kGeneration,
          .attr = SomeStat(),
          .entry_timeout = absl::InfiniteDuration(),
          .attr_timeout = absl::Milliseconds(kAttrMilliseconds)};
}

void ExpectEntryOf(const fuse_entry_out &out, const EntryReply &entry) {
  EXPECT_EQ(out.nodeid, entry.nodeid);
  EXPECT_EQ(out.generation, entry.generation);
  WireTimeout entry_valid = ToWireTimeout(entry.entry_timeout);
  EXPECT_EQ(out.entry_valid, entry_valid.seconds);
  EXPECT_EQ(out.entry_valid_nsec, entry_valid.nanoseconds);
  WireTimeout attr_valid = ToWireTimeout(entry.attr_timeout);
  EXPECT_EQ(out.attr_valid, attr_valid.seconds);
  EXPECT_EQ(out.attr_valid_nsec, attr_valid.nanoseconds);
  ExpectAttrOf(out.attr, entry.attr);
}

TEST(FuseWireEncodeTest, Headers) {
  auto header = As<fuse_out_header>(EncodeReplyHeader(kUnique, kSize));
  EXPECT_EQ(header.len, sizeof(fuse_out_header) + kSize);
  EXPECT_EQ(header.error, 0);
  EXPECT_EQ(header.unique, kUnique);

  absl::StatusOr<ReplyError> enoent = ReplyError::FromErrno(ENOENT);
  ASSERT_THAT(enoent, IsOk());
  auto error = As<fuse_out_header>(EncodeErrorReply(kUnique, *enoent));
  EXPECT_EQ(error.len, sizeof(fuse_out_header));
  EXPECT_EQ(error.error, -ENOENT);
  EXPECT_EQ(error.unique, kUnique);
}

TEST(FuseWireEncodeTest, EntryAndAttr) {
  EntryReply entry = SomeEntry();
  ExpectEntryOf(As<fuse_entry_out>(EncodeEntry(entry)), entry);

  auto attr =
      As<fuse_attr_out>(EncodeAttr(SomeStat(), absl::InfiniteDuration()));
  EXPECT_EQ(attr.attr_valid, std::numeric_limits<uint64_t>::max());
  EXPECT_EQ(attr.attr_valid_nsec, kNanoseconds);
  EXPECT_EQ(attr.dummy, 0u);
  ExpectAttrOf(attr.attr, SomeStat());
}

TEST(FuseWireEncodeTest, ANegativeEntryIsNodeZero) {
  auto out =
      As<fuse_entry_out>(EncodeEntry({.entry_timeout = absl::InfiniteDuration(),
                                      .attr_timeout = absl::ZeroDuration()}));
  EXPECT_EQ(out.nodeid, 0u);
  EXPECT_EQ(out.entry_valid, std::numeric_limits<uint64_t>::max());
  EXPECT_EQ(out.attr_valid, 0u);
  EXPECT_EQ(out.attr.ino, 0u);
}

TEST(FuseWireEncodeTest, OpenIsPassthroughOnlyWithABackingId) {
  auto declined =
      As<fuse_open_out>(EncodeOpen({.fh = kFh, .backing_id = std::nullopt}));
  EXPECT_EQ(declined.fh, kFh);
  EXPECT_EQ(declined.open_flags, 0u);
  EXPECT_EQ(declined.backing_id, 0);

  auto passthrough =
      As<fuse_open_out>(EncodeOpen({.fh = kOtherFh, .backing_id = kBackingId}));
  EXPECT_EQ(passthrough.fh, kOtherFh);
  EXPECT_EQ(passthrough.open_flags, FOPEN_PASSTHROUGH);
  EXPECT_EQ(passthrough.backing_id, kBackingId);
}

TEST(FuseWireEncodeTest, CreateIsAnEntryThenAnOpen) {
  EntryReply entry = SomeEntry();
  WireBytes<kFuseCreateOutSize> bytes =
      EncodeCreate(entry, {.fh = kFh, .backing_id = kBackingId});
  fuse_entry_out out = {};
  std::memcpy(&out, bytes.data(), sizeof(out));
  ExpectEntryOf(out, entry);
  fuse_open_out open = {};
  std::memcpy(&open, bytes.data() + sizeof(out), sizeof(open));
  EXPECT_EQ(open.fh, kFh);
  EXPECT_EQ(open.open_flags, FOPEN_PASSTHROUGH);
  EXPECT_EQ(open.backing_id, kBackingId);
}

TEST(FuseWireEncodeTest, CountsAndOffsets) {
  EXPECT_EQ(As<fuse_write_out>(EncodeWritten(kSize)).size, kSize);
  EXPECT_EQ(
      As<fuse_write_out>(EncodeCopied(CopyWidth::kNarrow, kNarrowCopyLimit))
          .size,
      kNarrowCopyLimit);
  EXPECT_EQ(As<fuse_copy_file_range_out>(EncodeCopied(CopyWidth::kWide, kLarge))
                .bytes_copied,
            kLarge);
  EXPECT_EQ(
      As<fuse_lseek_out>(EncodeLseek(static_cast<int64_t>(kLarge))).offset,
      kLarge);
  EXPECT_EQ(As<fuse_getxattr_out>(EncodeXattrSize(kSize)).size, kSize);
}

TEST(FuseWireEncodeTest, Statfs) {
  // chosen: distinct values; 255 is NAME_MAX.
  constexpr uint32_t kFragment = 1024;
  constexpr uint64_t kBlocks = 3;
  constexpr uint64_t kFree = 4;
  constexpr uint64_t kAvailable = 5;
  constexpr uint64_t kFiles = 6;
  constexpr uint64_t kFreeFiles = 7;
  constexpr uint32_t kNameMax = 255;
  struct statvfs stats = {};
  stats.f_bsize = kSize;
  stats.f_frsize = kFragment;
  stats.f_blocks = kBlocks;
  stats.f_bfree = kFree;
  stats.f_bavail = kAvailable;
  stats.f_files = kFiles;
  stats.f_ffree = kFreeFiles;
  stats.f_namemax = kNameMax;
  auto out = As<fuse_statfs_out>(EncodeStatfs(stats));
  EXPECT_EQ(out.st.bsize, kSize);
  EXPECT_EQ(out.st.frsize, kFragment);
  EXPECT_EQ(out.st.blocks, kBlocks);
  EXPECT_EQ(out.st.bfree, kFree);
  EXPECT_EQ(out.st.bavail, kAvailable);
  EXPECT_EQ(out.st.files, kFiles);
  EXPECT_EQ(out.st.ffree, kFreeFiles);
  EXPECT_EQ(out.st.namelen, kNameMax);
}

TEST(FuseWireEncodeTest, IoctlIsItsResultThenItsOutput) {
  std::string bytes = EncodeIoctl(-ENOTTY, kData);
  ASSERT_EQ(bytes.size(), sizeof(fuse_ioctl_out) + kData.size());
  fuse_ioctl_out out = {};
  std::memcpy(&out, bytes.data(), sizeof(out));
  EXPECT_EQ(out.result, -ENOTTY);
  EXPECT_EQ(out.flags, 0u);
  EXPECT_EQ(out.in_iovs, 0u);
  EXPECT_EQ(out.out_iovs, 0u);
  EXPECT_EQ(bytes.substr(sizeof(out)), kData);
  EXPECT_EQ(EncodeIoctl(0, "").size(), sizeof(fuse_ioctl_out));
}

TEST(FuseWireEncodeTest, InvalInodeIsANotification) {
  WireBytes<kFuseInvalInodeSize> bytes =
      EncodeInvalInode(kNode, -1, static_cast<int64_t>(kSize));
  fuse_out_header header = {};
  std::memcpy(&header, bytes.data(), sizeof(header));
  EXPECT_EQ(header.len, kFuseInvalInodeSize);
  EXPECT_EQ(header.error, FUSE_NOTIFY_INVAL_INODE);
  EXPECT_EQ(header.unique, 0u);
  fuse_notify_inval_inode_out body = {};
  std::memcpy(&body, bytes.data() + sizeof(header), sizeof(body));
  EXPECT_EQ(body.ino, kNode);
  EXPECT_EQ(body.off, -1);
  EXPECT_EQ(body.len, static_cast<int64_t>(kSize));
}

// ---- Directory entries ----

TEST(FuseWireDirentTest, SizesArePaddedToEightBytes) {
  // FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + n) for names of 1, 7, 8, 9 and 255
  // (NAME_MAX) bytes, and FUSE_NAME_OFFSET_DIRENTPLUS's.
  constexpr size_t kName7 = 7;
  constexpr size_t kName8 = 8;
  constexpr size_t kName9 = 9;
  constexpr size_t kNameMax = 255;
  for (size_t n : {size_t{1}, kName7, kName8, kName9, kNameMax}) {
    SCOPED_TRACE(n);
    EXPECT_EQ(DirentWriter::Size(n), FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + n));
    EXPECT_EQ(DirentWriter::PlusSize(n),
              FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET_DIRENTPLUS + n));
    EXPECT_EQ(DirentWriter::Size(n) % sizeof(uint64_t), 0u);
  }
  EXPECT_EQ(DirentWriter::Size(kName7), DirentWriter::Size(kName8));
  EXPECT_LT(DirentWriter::Size(kName8), DirentWriter::Size(kName9));
}

TEST(FuseWireDirentTest, AnEntryIsItsDirentThenItsPaddedName) {
  constexpr std::string_view kName = "abc";
  constexpr std::string_view kPadded("abc\0\0\0\0\0", sizeof(uint64_t));
  size_t size = DirentWriter::Size(kName.size());
  std::vector<char> buffer(2 * size, 'x');
  DirentWriter writer(buffer);
  ASSERT_TRUE(writer.Add(kName, kNode, S_IFDIR | kMode, kOffset));
  ASSERT_EQ(writer.size(), size);
  fuse_dirent dirent = {};
  std::memcpy(&dirent, buffer.data(), FUSE_NAME_OFFSET);
  EXPECT_EQ(dirent.ino, kNode);
  EXPECT_EQ(dirent.off, kOffset);
  EXPECT_EQ(dirent.namelen, kName.size());
  EXPECT_EQ(dirent.type, (S_IFDIR >> kDirentTypeShift));
  EXPECT_EQ(std::string_view(buffer.data() + FUSE_NAME_OFFSET, kPadded.size()),
            kPadded);
  EXPECT_EQ(buffer[size], 'x');
}

TEST(FuseWireDirentTest, AnEntryThatDoesNotFitIsNotWritten) {
  size_t first = DirentWriter::Size(1);
  std::vector<char> buffer((2 * first) - 1, 'x');
  DirentWriter writer(buffer);
  ASSERT_TRUE(writer.Add("a", kNode, S_IFREG, 1));
  EXPECT_FALSE(writer.Add("b", kOtherNode, S_IFREG, 2));
  EXPECT_EQ(writer.size(), first);
  EXPECT_EQ(buffer[first], 'x');

  // One that just fits.
  std::vector<char> exact(2 * first);
  DirentWriter full(exact);
  ASSERT_TRUE(full.Add("a", kNode, S_IFREG, 1));
  EXPECT_TRUE(full.Add("b", kOtherNode, S_IFREG, 2));
  EXPECT_EQ(full.size(), exact.size());
  EXPECT_FALSE(full.Add("", kNode, S_IFREG, kOffset));
}

TEST(FuseWireDirentTest, APlusEntryIsAnEntryOutThenADirent) {
  constexpr std::string_view kName = "plus1";
  constexpr std::string_view kPadded("plus1\0\0\0", sizeof(uint64_t));
  EntryReply entry = SomeEntry();
  std::vector<char> buffer(DirentWriter::PlusSize(kName.size()));
  DirentWriter writer(buffer);
  ASSERT_TRUE(writer.AddPlus(kName, entry, kOffset));
  EXPECT_EQ(writer.size(), buffer.size());
  fuse_entry_out out = {};
  std::memcpy(&out, buffer.data(), sizeof(out));
  ExpectEntryOf(out, entry);
  fuse_dirent dirent = {};
  std::memcpy(&dirent, buffer.data() + sizeof(out), FUSE_NAME_OFFSET);
  EXPECT_EQ(dirent.ino, entry.attr.st_ino);
  EXPECT_EQ(dirent.off, kOffset);
  EXPECT_EQ(dirent.namelen, kName.size());
  EXPECT_EQ(dirent.type, entry.attr.st_mode >> kDirentTypeShift);
  EXPECT_EQ(std::string_view(buffer.data() + FUSE_NAME_OFFSET_DIRENTPLUS,
                             kPadded.size()),
            kPadded);
  EXPECT_FALSE(writer.AddPlus("x", entry, kOffset));
}

// ---- INIT ----

TEST(FuseWireInitTest, OnlyAnOfferedFlagIsGranted) {
  InitOffer offer = {.flags = FUSE_ASYNC_READ | FUSE_INIT_EXT};
  InitGrants grants(offer);
  EXPECT_TRUE(grants.Grant(InitFlag::kAsyncRead));
  EXPECT_FALSE(grants.Grant(InitFlag::kPassthrough));
  EXPECT_EQ(grants.flags(), FUSE_ASYNC_READ);
}

TEST(FuseWireInitTest, TheReplyCarriesTheGrantsAndTheLimits) {
  // chosen: what libfuse sends for dcfs on 4 KiB pages: 1 MiB writes, 256
  // pages (lib/fuse_lowlevel.c:_do_init, libfuse 3.18.2).
  constexpr uint32_t kMaxWrite = 1u << 20;
  constexpr uint16_t kMaxPages = 256;
  // A minor above dcfs's own: the reply names dcfs's, never the kernel's.
  InitOffer offer = {.major = FUSE_KERNEL_VERSION,
                     .minor = kFuseProtocolMinor + 1,
                     .flags = FUSE_ASYNC_READ | FUSE_MAX_PAGES | FUSE_INIT_EXT |
                              FUSE_PASSTHROUGH};
  InitGrants grants(offer);
  for (InitFlag flag : {InitFlag::kAsyncRead, InitFlag::kMaxPages,
                        InitFlag::kInitExt, InitFlag::kPassthrough}) {
    EXPECT_TRUE(grants.Grant(flag));
  }
  auto out =
      As<fuse_init_out>(EncodeInit(grants, {.max_readahead = kMaxReadahead,
                                            .max_write = kMaxWrite,
                                            .max_pages = kMaxPages,
                                            .time_gran = 1,
                                            .max_stack_depth = 2}));
  EXPECT_EQ(out.major, kFuseProtocolMajor);
  EXPECT_EQ(out.minor, kFuseProtocolMinor);
  EXPECT_EQ(out.max_readahead, kMaxReadahead);
  EXPECT_EQ(out.flags, FUSE_ASYNC_READ | FUSE_MAX_PAGES | FUSE_INIT_EXT);
  EXPECT_EQ(out.flags2, FUSE_PASSTHROUGH >> kFlags2Shift);
  EXPECT_EQ(out.max_background, 0u);
  EXPECT_EQ(out.congestion_threshold, 0u);
  EXPECT_EQ(out.max_write, kMaxWrite);
  EXPECT_EQ(out.time_gran, 1u);
  EXPECT_EQ(out.max_pages, kMaxPages);
  EXPECT_EQ(out.map_alignment, 0u);
  EXPECT_EQ(out.max_stack_depth, 2u);
  EXPECT_EQ(out.request_timeout, 0u);
}

}  // namespace
}  // namespace dcfs
