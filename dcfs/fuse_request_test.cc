// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/fuse_request.h"

// libfuse's dirent functions are the oracle of AppendDirEntries'.
#define FUSE_USE_VERSION FUSE_MAKE_VERSION(3, 18)

// include-cleaner attributes struct iovec to this header, not <sys/uio.h>.
#include <bits/types/struct_iovec.h>
#include <fcntl.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/base/log_severity.h"
#include "absl/log/log_entry.h"
#include "absl/log/log_sink.h"
#include "absl/log/log_sink_registry.h"
#include "absl/status/status.h"
#include "absl/time/time.h"
#include "dcfs/backing.h"
#include "dcfs/fuse_wire.h"
#include "dcfs/status.h"
#include "fuse_lowlevel.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

struct stat MakeStat(ino_t ino, mode_t mode) {
  struct stat st = {};
  st.st_ino = ino;
  st.st_mode = mode;
  return st;
}

EntryReply MakeEntryParam(uint64_t ino, mode_t mode) {
  EntryReply entry = {};
  entry.nodeid = ino;
  entry.attr.st_ino = ino;
  entry.attr.st_mode = mode;
  return entry;
}

// `entry` as libfuse's own struct, for the oracle's size measure.
fuse_entry_param ToLibfuse(const EntryReply &entry) {
  fuse_entry_param param = {};
  param.ino = entry.nodeid;
  param.generation = entry.generation;
  param.attr = entry.attr;
  param.attr_timeout = absl::ToDoubleSeconds(entry.attr_timeout);
  param.entry_timeout = absl::ToDoubleSeconds(entry.entry_timeout);
  return param;
}

TEST(AppendDirEntriesTest, FitsEverythingWhenBufferIsLargeEnough) {
  std::vector<FuseDirEntry> entries = {
      {.name = ".", .stbuf = MakeStat(1, S_IFDIR), .off = 1},
      {.name = "..", .stbuf = MakeStat(1, S_IFDIR), .off = 2},
      {.name = "foo", .stbuf = MakeStat(2, S_IFREG), .off = 3},
  };
  // A size query (null req/buf, as libfuse's fuse_add_direntry allows) for
  // the total space all three entries need.
  size_t total = 0;
  for (const FuseDirEntry &e : entries) {
    total += fuse_add_direntry(
        /*req=*/nullptr, /*buf=*/nullptr, /*bufsize=*/0, e.name.c_str(),
        &e.stbuf, e.off);
  }

  // libfuse 3.18.2's sizes, recorded: a 24-byte fuse_dirent header and the
  // name, each padded to 8 bytes (FUSE_DIRENT_ALIGN): 32 for ".", ".." and
  // "foo": 96 together.
  constexpr size_t kThreeEntries = 96;
  EXPECT_EQ(total, kThreeEntries);

  std::vector<char> buf(kThreeEntries);
  size_t used = AppendDirEntries(buf.data(), buf.size(), entries);
  EXPECT_EQ(used, kThreeEntries);
}

TEST(AppendDirEntriesTest, StopsBeforeAnEntryThatDoesNotFit) {
  std::vector<FuseDirEntry> entries = {
      {.name = ".", .stbuf = MakeStat(1, S_IFDIR), .off = 1},
      {.name = "..", .stbuf = MakeStat(1, S_IFDIR), .off = 2},
  };
  size_t first_size =
      fuse_add_direntry(nullptr, nullptr, 0, entries[0].name.c_str(),
                        &entries[0].stbuf, entries[0].off);

  constexpr size_t kOneEntry = 32;  // libfuse 3.18.2's, recorded (above).
  EXPECT_EQ(first_size, kOneEntry);

  // Room for exactly the first entry, and nothing more.
  std::vector<char> buf(kOneEntry);
  size_t used = AppendDirEntries(buf.data(), buf.size(), entries);
  EXPECT_EQ(used, kOneEntry);
}

TEST(AppendDirEntriesTest, ZeroSizeBufferYieldsNothing) {
  std::vector<FuseDirEntry> entries = {
      {.name = "x", .stbuf = MakeStat(1, S_IFREG), .off = 1},
  };
  EXPECT_EQ(AppendDirEntries(nullptr, 0, entries), 0);
}

TEST(AppendDirEntriesPlusTest, FitsEverythingWhenBufferIsLargeEnough) {
  std::vector<FuseDirEntryPlus> entries = {
      {.name = ".", .entry = MakeEntryParam(1, S_IFDIR), .off = 1},
      {.name = "foo", .entry = MakeEntryParam(2, S_IFREG), .off = 2},
  };
  size_t total = 0;
  for (const FuseDirEntryPlus &e : entries) {
    fuse_entry_param param = ToLibfuse(e.entry);
    total += fuse_add_direntry_plus(nullptr, nullptr, 0, e.name.c_str(), &param,
                                    e.off);
  }

  // libfuse 3.18.2's sizes, recorded: a 128-byte fuse_entry_out and a
  // 24-byte fuse_dirent header and the name, the dirent padded to 8 bytes:
  // 160 for "." and for "foo": 320 together.
  constexpr size_t kTwoEntries = 320;
  EXPECT_EQ(total, kTwoEntries);

  std::vector<char> buf(kTwoEntries);
  size_t used = AppendDirEntriesPlus(buf.data(), buf.size(), entries);
  EXPECT_EQ(used, kTwoEntries);
}

TEST(AppendDirEntriesPlusTest, StopsBeforeAnEntryThatDoesNotFit) {
  std::vector<FuseDirEntryPlus> entries = {
      {.name = ".", .entry = MakeEntryParam(1, S_IFDIR), .off = 1},
      {.name = "foo", .entry = MakeEntryParam(2, S_IFREG), .off = 2},
  };
  fuse_entry_param first = ToLibfuse(entries[0].entry);
  size_t first_size = fuse_add_direntry_plus(
      nullptr, nullptr, 0, entries[0].name.c_str(), &first, entries[0].off);

  constexpr size_t kOneEntry = 160;  // libfuse 3.18.2's, recorded (above).
  EXPECT_EQ(first_size, kOneEntry);

  std::vector<char> buf(kOneEntry);
  size_t used = AppendDirEntriesPlus(buf.data(), buf.size(), entries);
  EXPECT_EQ(used, kOneEntry);
}

TEST(StatusToErrnoTest, ErrnoPayloadStatusRoundTrips) {
  absl::Status s = ErrnoToStatus(ENOENT, "open");
  EXPECT_EQ(StatusToErrno(s), ENOENT);
}

TEST(StatusToErrnoTest, PlainCodeStatusUsesFallbackMapping) {
  absl::Status s = absl::PermissionDeniedError("no");
  EXPECT_EQ(StatusToErrno(s), EPERM);
}

// A message FuseRequest wrote: its header's error and its body.
struct Written {
  int32_t error = 0;
  std::string body;
};

// The device's side of FuseRequest's replies: each message written.
class Capture final : public ReplySink {
 public:
  absl::Status Write(std::span<const struct iovec> parts) override {
    std::string message;
    for (const struct iovec &part : parts) {
      message.append(static_cast<const char *>(part.iov_base), part.iov_len);
    }
    EXPECT_GE(message.size(), kFuseOutHeaderSize);
    // fuse_out_header: len, error, unique.
    constexpr size_t kErrorOffset = sizeof(uint32_t);
    Written written;
    std::memcpy(&written.error, message.data() + kErrorOffset,
                sizeof(written.error));
    written.body = message.substr(kFuseOutHeaderSize);
    messages.push_back(std::move(written));
    return absl::OkStatus();
  }
  std::vector<Written> messages;
};

// A request of `body`'s type with a header of its own, for FuseRequest.
DecodedRequest SomeRequest(RequestBody body = StatfsRequest{}) {
  // chosen: a unique and a node.
  constexpr uint64_t kUnique = 42;
  return {.header = {.unique = kUnique, .nodeid = 1}, .body = std::move(body)};
}

// The text of every ERROR logged while it lives.
class ErrorCapture : public absl::LogSink {
 public:
  ErrorCapture() { absl::AddLogSink(this); }
  ErrorCapture(const ErrorCapture &) = delete;
  ErrorCapture &operator=(const ErrorCapture &) = delete;
  ErrorCapture(ErrorCapture &&) = delete;
  ErrorCapture &operator=(ErrorCapture &&) = delete;
  ~ErrorCapture() override { absl::RemoveLogSink(this); }
  void Send(const absl::LogEntry &entry) override {
    if (entry.log_severity() >= absl::LogSeverity::kError) {
      lines.emplace_back(entry.text_message());
    }
  }
  std::vector<std::string> lines;
};

// FORGET has no reply to carry an error in: a second ReplyNone (a bug) is
// refused and logged once, and neither writes anything.
TEST(FuseRequestTest, ReplyNoneTwiceRepliesOnceAndLogsOnce) {
  ErrorCapture errors;
  Capture capture;
  DecodedRequest request = SomeRequest(ForgetRequest{});
  {
    FuseRequest req(capture, request);
    req.ReplyNone();
    EXPECT_TRUE(req.replied());
    req.ReplyNone();
  }
  EXPECT_TRUE(capture.messages.empty());
  EXPECT_THAT(errors.lines,
              ::testing::ElementsAre(::testing::HasSubstr("already replied")));
}

// The request's credentials go with it: asked after the reply (a bug), the
// question is refused.
TEST(FuseRequestTest, CapFsetidAfterTheReplyIsRefused) {
  Capture capture;
  DecodedRequest request = SomeRequest(ForgetRequest{});
  FuseRequest req(capture, request);
  req.ReplyNone();
  ProcDir proc;
  EXPECT_FALSE(req.CallerHasCapFsetid(proc).ok());
  EXPECT_FALSE(req.CallerHasNamespacedCapFsetidOver(proc, 0, 0).ok());
}

// A request its op did not reply to (a bug) is answered with ECOMM when it
// goes, so that the kernel does not wait for it forever, and logged.
TEST(FuseRequestTest, AnUnrepliedRequestIsAnsweredWithEcommAndLogged) {
  ErrorCapture errors;
  Capture capture;
  DecodedRequest request = SomeRequest();
  {
    FuseRequest req(capture, request);
  }
  ASSERT_EQ(capture.messages.size(), 1u);
  EXPECT_EQ(ErrnoToErrorName(-capture.messages[0].error), "ECOMM");
  EXPECT_THAT(errors.lines, ::testing::ElementsAre(::testing::HasSubstr(
                                "Replying to FuseRequest in destructor")));
}

constexpr uint64_t kHandle = 7;
constexpr int32_t kBackingId = 3;

// An open reply is fuse_open_out (fh, open_flags, backing_id), fuse_wire's
// encoding, sent as one message after its header, with FOPEN_PASSTHROUGH
// for a backing id.
TEST(FuseRequestTest, ReplyOpenSendsItsBodyAfterItsHeader) {
  Capture capture;
  DecodedRequest request = SomeRequest(OpenRequest{});
  FuseRequest req(capture, request);
  OpenReply open{.fh = kHandle, .backing_id = kBackingId};
  ASSERT_TRUE(req.ReplyOpen(open).ok());
  WireBytes<kFuseOpenOutSize> expected = EncodeOpen(open);
  ASSERT_EQ(capture.messages.size(), 1u);
  EXPECT_EQ(capture.messages[0].error, 0);
  EXPECT_EQ(capture.messages[0].body,
            std::string(expected.data(), expected.size()));
  EXPECT_TRUE(req.replied());
}

// Errno 0 is a success with no body (UNLINK, FLUSH, RELEASE, ...), never an
// error reply; any other errno is an error reply with no body.
TEST(FuseRequestTest, ReplyErrnoZeroIsAnEmptySuccessNotAnError) {
  Capture capture;
  DecodedRequest request = SomeRequest();
  {
    FuseRequest req(capture, request);
    ASSERT_TRUE(req.ReplyErrno(0).ok());
    EXPECT_EQ(req.errno_sent(), 0);
  }
  {
    FuseRequest req(capture, request);
    ASSERT_TRUE(req.ReplyErrno(ENOENT).ok());
  }
  ASSERT_EQ(capture.messages.size(), 2u);
  EXPECT_EQ(capture.messages[0].error, 0);
  EXPECT_EQ(capture.messages[0].body, "");
  EXPECT_EQ(capture.messages[1].error, -ENOENT);
  EXPECT_EQ(capture.messages[1].body, "");
}

// A create reply is the entry then the open part, one message; OpenReply
// carries a handle and a backing id and no other open flag, so neither
// reply can be asked for one.
TEST(FuseRequestTest, ReplyCreateSendsItsBodyAfterItsHeader) {
  Capture capture;
  DecodedRequest request = SomeRequest(CreateRequest{});
  FuseRequest req(capture, request);
  EntryReply entry = MakeEntryParam(2, S_IFREG);
  OpenReply open{.fh = kHandle, .backing_id = kBackingId};
  ASSERT_TRUE(req.ReplyCreate(entry, open).ok());
  WireBytes<kFuseCreateOutSize> expected = EncodeCreate(entry, open);
  ASSERT_EQ(capture.messages.size(), 1u);
  EXPECT_EQ(capture.messages[0].body,
            std::string(expected.data(), expected.size()));
  EXPECT_TRUE(req.replied());
}

// A write's count is fuse_write_out's; a copy's is the width its request
// asked: COPY_FILE_RANGE's 32 bits, COPY_FILE_RANGE_64's 64 (libfuse
// 3.18.2's fuse_reply_write, lib/fuse_lowlevel.c).
TEST(FuseRequestTest, ReplyWriteIsTheWidthOfItsRequest) {
  // chosen: a count, and one beyond 32 bits.
  constexpr size_t kWritten = 4096;
  constexpr uint64_t kWide = uint64_t{1} << 40;
  Capture capture;
  DecodedRequest write = SomeRequest(WriteRequest{});
  FuseRequest(capture, write).ReplyWrite(kWritten).IgnoreError();
  DecodedRequest narrow =
      SomeRequest(CopyFileRangeRequest{.width = CopyWidth::kNarrow});
  FuseRequest(capture, narrow).ReplyWrite(kWritten).IgnoreError();
  DecodedRequest wide =
      SomeRequest(CopyFileRangeRequest{.width = CopyWidth::kWide});
  FuseRequest(capture, wide).ReplyWrite(kWide).IgnoreError();
  ASSERT_EQ(capture.messages.size(), 3u);
  WireBytes<kFuseEightByteOutSize> written = EncodeWritten(kWritten);
  EXPECT_EQ(capture.messages[0].body,
            std::string(written.data(), written.size()));
  WireBytes<kFuseEightByteOutSize> copied =
      EncodeCopied(CopyWidth::kNarrow, kWritten);
  EXPECT_EQ(capture.messages[1].body,
            std::string(copied.data(), copied.size()));
  WireBytes<kFuseEightByteOutSize> copied_wide =
      EncodeCopied(CopyWidth::kWide, kWide);
  EXPECT_EQ(capture.messages[2].body,
            std::string(copied_wide.data(), copied_wide.size()));
}

}  // namespace
}  // namespace dcfs
