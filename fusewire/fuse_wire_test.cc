// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The FUSE wire module on its own: each request decoded from the bytes the
// kernel sends, each malformed message refused with EIO, and each reply
// encoded field by field against the kernel's structs.
#include "fusewire/fuse_wire.h"

#include <linux/fuse.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;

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
constexpr uint32_t kMode = 0640;
constexpr uint64_t kNlookup = 3;
constexpr uint64_t kTime = 1700000000;
constexpr uint32_t kNanoseconds = 999999999;
constexpr uint32_t kMaxReadahead = 131072;
constexpr uint64_t kGeneration = 28;
constexpr int32_t kBackingId = 31;
constexpr uint64_t kLarge = uint64_t{1} << 40;
constexpr std::string_view kData = "hello";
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

// `message` in a heap block of exactly its size: the decoder reading past the
// end of the message is then an overflow, which AddressSanitizer reports. The
// proofs of tools/parser_proof (F3074) hold for every message up to a bound
// but run on no sanitizer's allocator and on x86-64 only, so this and the next
// sweep stay: they are what runs the decoder under ASan and on arm64.
std::unique_ptr<char[]> absl_nonnull ExactCopy(const std::string &message) {
  auto block = std::make_unique<char[]>(message.size());
  std::ranges::copy(message, block.get());
  return block;
}

// A refused message gets EIO, and the refusal is dcfs's own.
void ExpectRefused(const std::string &message,
                   SessionState state = SessionState::kInitialized) {
  std::unique_ptr<char[]> block = ExactCopy(message);
  absl::StatusOr<DecodedRequest> decoded =
      DecodeDeviceMessage(SpanOf(block.get(), message.size()), state);
  EXPECT_EQ(StatusToErrno(decoded.status()), EIO) << decoded.status();
  EXPECT_TRUE(ProducedByDcfs(decoded.status()));
}

// ---- The header and the session's state ----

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
    std::unique_ptr<char[]> block = ExactCopy(message);
    absl::StatusOr<DecodedRequest> decoded = DecodeDeviceMessage(
        SpanOf(block.get(), message.size()), SessionState::kInitialized);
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

// NamedValidBits gives each flag of the changes its own bit of the kernel's
// valid word, and no other: each alone, and all together.
TEST(FuseWireDecodeTest, NamedValidBitsAreTheKernelsBitsOfTheChanges) {
  constexpr std::array<std::pair<bool AttrChanges::*, uint32_t>, 10> kBits = {{
      {&AttrChanges::mode, FATTR_MODE},
      {&AttrChanges::uid, FATTR_UID},
      {&AttrChanges::gid, FATTR_GID},
      {&AttrChanges::size, FATTR_SIZE},
      {&AttrChanges::atime, FATTR_ATIME},
      {&AttrChanges::mtime, FATTR_MTIME},
      {&AttrChanges::atime_now, FATTR_ATIME_NOW},
      {&AttrChanges::mtime_now, FATTR_MTIME_NOW},
      {&AttrChanges::ctime, FATTR_CTIME},
      {&AttrChanges::kill_suidgid, FATTR_KILL_SUIDGID},
  }};
  EXPECT_EQ(NamedValidBits(AttrChanges{}), 0u);
  AttrChanges all;
  uint32_t every = 0;
  for (const auto &[field, bit] : kBits) {
    AttrChanges one;
    one.*field = true;
    EXPECT_EQ(NamedValidBits(one), bit);
    all.*field = true;
    every |= bit;
  }
  EXPECT_EQ(NamedValidBits(all), every);
  AttrChanges unnamed;
  unnamed.unnamed_bits = true;
  EXPECT_EQ(NamedValidBits(unnamed), 0u);
}

// A field whose flag is not set is not read: the kernel leaves what it likes
// there.
TEST(FuseWireDecodeTest, AFieldWithoutItsFlagIsNoneOfTheRequest) {
  fuse_getattr_in getattr = {};
  getattr.fh = kFh;
  std::string message = Message(FUSE_GETATTR, Raw(getattr));
  EXPECT_EQ(DecodeAs<GetattrRequest>(message).fh, std::nullopt);
  getattr.getattr_flags = FUSE_GETATTR_FH;
  message = Message(FUSE_GETATTR, Raw(getattr));
  EXPECT_EQ(DecodeAs<GetattrRequest>(message).fh, kFh);

  fuse_setattr_in setattr = {};
  setattr.fh = kFh;
  message = Message(FUSE_SETATTR, Raw(setattr));
  EXPECT_EQ(DecodeAs<SetattrRequest>(message).fh, std::nullopt);
  setattr.valid = FATTR_FH;
  message = Message(FUSE_SETATTR, Raw(setattr));
  EXPECT_EQ(DecodeAs<SetattrRequest>(message).fh, kFh);

  fuse_init_in init = {};
  init.flags = FUSE_ASYNC_READ;
  init.flags2 = 1;
  message = Message(FUSE_INIT, Raw(init));
  absl::StatusOr<DecodedRequest> decoded =
      Decode(message, SessionState::kAwaitingInit);
  ASSERT_THAT(decoded, IsOk());
  EXPECT_EQ(std::get<InitRequest>(decoded->body).offer.flags,
            uint64_t{FUSE_ASYNC_READ});
}

// A copy's length is cut to what its reply can count: a narrow one's alone.
TEST(FuseWireDecodeTest, OnlyANarrowCopyIsCutToItsRepliesCount) {
  fuse_copy_file_range_in copy = {};
  copy.len = kLarge;
  std::string in = Raw(copy);
  std::string narrow = Message(FUSE_COPY_FILE_RANGE, in);
  EXPECT_EQ(DecodeAs<CopyFileRangeRequest>(narrow).length, kNarrowCopyLimit);
  std::string wide = Message(FUSE_COPY_FILE_RANGE_64, in);
  EXPECT_EQ(DecodeAs<CopyFileRangeRequest>(wide).length, kLarge);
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

// The kernel never asks again for an op that was answered ENOSYS, so a backing
// call's is told otherwise; an opcode dcfs does not serve says it by name.
TEST(FuseWireErrorTest, ABackingsEnosysIsNoAnswerToAnOp) {
  EXPECT_EQ(ErrnumOf(ENOSYS), EOPNOTSUPP);
  EXPECT_EQ(ReplyError::Of<ENOSYS>().errnum(), ENOSYS);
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
  return Load<T>(bytes);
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
  auto out = Load<fuse_entry_out>(bytes);
  ExpectEntryOf(out, entry);
  auto open = Load<fuse_open_out>(std::span(bytes).subspan(sizeof(out)));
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
  auto out = Load<fuse_ioctl_out>(bytes);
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
  auto header = Load<fuse_out_header>(bytes);
  EXPECT_EQ(header.len, kFuseInvalInodeSize);
  EXPECT_EQ(header.error, FUSE_NOTIFY_INVAL_INODE);
  EXPECT_EQ(header.unique, 0u);
  auto body = Load<fuse_notify_inval_inode_out>(
      std::span(bytes).subspan(sizeof(header)));
  EXPECT_EQ(body.ino, kNode);
  EXPECT_EQ(body.off, -1);
  EXPECT_EQ(body.len, static_cast<int64_t>(kSize));
}

// ---- Directory entries ----

TEST(FuseWireDirentTest, SizesArePaddedToEightBytes) {
  // FUSE_DIRENT_ALIGN(FUSE_NAME_OFFSET + n) for names of 1 to 255 (NAME_MAX)
  // bytes, and FUSE_NAME_OFFSET_DIRENTPLUS's.
  constexpr size_t kName7 = 7;
  constexpr size_t kName8 = 8;
  constexpr size_t kName9 = 9;
  constexpr size_t kNameMax = 255;
  for (size_t n = 1; n <= kNameMax; ++n) {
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
  auto dirent = Load<fuse_dirent>(buffer);
  EXPECT_EQ(dirent.ino, kNode);
  EXPECT_EQ(dirent.off, kOffset);
  EXPECT_EQ(dirent.namelen, kName.size());
  EXPECT_EQ(dirent.type, (S_IFDIR >> kDirentTypeShift));
  EXPECT_EQ(std::string_view(buffer.data(), buffer.size())
                .substr(FUSE_NAME_OFFSET, kPadded.size()),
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
  auto out = Load<fuse_entry_out>(buffer);
  ExpectEntryOf(out, entry);
  auto dirent = Load<fuse_dirent>(std::span(buffer).subspan(sizeof(out)));
  EXPECT_EQ(dirent.ino, entry.attr.st_ino);
  EXPECT_EQ(dirent.off, kOffset);
  EXPECT_EQ(dirent.namelen, kName.size());
  EXPECT_EQ(dirent.type, entry.attr.st_mode >> kDirentTypeShift);
  EXPECT_EQ(std::string_view(buffer.data(), buffer.size())
                .substr(FUSE_NAME_OFFSET_DIRENTPLUS, kPadded.size()),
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
